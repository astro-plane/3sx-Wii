// Wii ADX music player (replaces adx.c + adx_decoder.c, which go through SDL audio streams and SDL_IOStream).
//
// All music work runs on its own thread, so nothing about music can hold up a game frame:
//  * The game thread only sends requests (start / queue / stop) through a small command queue and reads status
//    counters. It never waits on the music thread.
//  * The music thread owns the track list. It streams each file from the card in 32 KB pieces (its own unbuffered
//    FILE*), decodes ADX into a ring buffer of 48 kHz stereo frames keeping ~400 ms queued, and loops from the loop
//    start with the decoder history saved there (no decoded copy of the loop is kept; the PC version caches ~20 MB).
//    Decoding only reads the part of a file that has arrived, so a song starts after its first piece.
//  * The audio thread (port/sound/wii_audio.c) mixes from the ring (ADX_Mix) and wakes the music thread after each
//    block, so it refills as the ring drains.
//  * The music thread never allocates or frees memory (the MEM2 allocator has no lock): the game thread allocates
//    each file buffer and frees buffers the music thread hands back.
// Same track semantics as the PC version: ADX_StartAfs / ADX_StartMem start a looping track; ADX_EntryAfs queues
// a non-looping one to play after the current one (seamless BGM).
#if CRS_APP_DRIVER_WII

#include "port/sound/adx.h"
#include "port/sound/wii_audio.h"

#include <SDL3/SDL.h>
#include <gccore.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define ADX_RATE 48000
#define RING_FRAMES 32768                   // 683 ms; power of two
#define QUEUE_TARGET (ADX_RATE * 400 / 1000) // frames to keep queued
#define TRACKS_MAX 10
#define LOAD_CHUNK (32 * 1024) // bytes per card read
#define MUSIC_PRIO 70          // above the game thread (64), below the audio mixer (80)
#define CMD_MAX 16             // power of two
#define FREE_MAX 32            // power of two

bool AFS_WiiGetEntry(size_t file_num, uint32_t* offset, uint32_t* size, const char** path);

typedef struct Track {
    uint8_t* data;
    size_t size;
    size_t loaded; // bytes present
    uint32_t file_offset;
    bool streamed;
    bool owned;
    bool parsed;
    bool loop;
    int channels;
    uint32_t data_offset;
    uint32_t total;
    uint32_t loop_begin, loop_end;
    int32_t coef1, coef2;
    uint32_t index;
    int32_t hist[2][2];
    int32_t loop_hist[2][2];
} Track;

typedef struct Command {
    uint32_t gen; // tracks of an older generation are dropped (ADX_Stop starts a new one)
    uint8_t* data;
    size_t size;
    uint32_t file_offset;
    bool streamed;
    bool owned;
    bool loop;
} Command;

// ---- shared state ----
static s16 ring[RING_FRAMES * 2];
static volatile uint32_t ring_r; // frames consumed (audio thread)
static volatile uint32_t ring_w; // frames produced (music thread)
static volatile bool paused = true;
static volatile int32_t gain_q12 = 4096;
static volatile uint32_t gen;      // current generation (game thread writes)
static volatile uint32_t finished; // (generation << 16) | tracks of that generation finished (music thread writes)

static Command cmds[CMD_MAX];
static volatile uint32_t cmd_w, cmd_r; // game thread produces, music thread consumes
static void* free_q[FREE_MAX];
static volatile uint32_t free_w, free_r; // music thread produces, game thread consumes

static sem_t music_sem;
static lwp_t music_thread;
static u8 music_stack[32 * 1024] ATTRIBUTE_ALIGN(32);
static FILE* music_file;
static volatile bool inited;

// ---- game-thread state ----
static uint32_t queued_count; // tracks queued in the current generation
static bool has_tracks;

// ---- music-thread state ----
static Track tracks[TRACKS_MAX];
static int num_tracks;
static int first_track;
static uint32_t track_gen;     // generation of the tracks in the list
static uint32_t finished_here; // finished count for track_gen

#define BARRIER() __asm__ volatile("" ::: "memory")

static uint16_t be16(const uint8_t* p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// ================================================================ music thread

// Hands an owned buffer back to the game thread for freeing.
static void give_back(void* p) {
    if (p == NULL) {
        return;
    }
    while (free_w - free_r >= FREE_MAX) {
        LWP_YieldThread(); // the game thread empties the queue every frame
    }
    free_q[free_w % FREE_MAX] = p;
    BARRIER();
    free_w++;
}

static void track_release(Track* t) {
    if (t->owned) {
        give_back(t->data);
    }
    memset(t, 0, sizeof(*t));
}

static void drop_all_tracks(void) {
    for (int i = 0; i < num_tracks; i++) {
        track_release(&tracks[(first_track + i) % TRACKS_MAX]);
    }
    num_tracks = 0;
    first_track = 0;
}

static void pop_first_track(void) {
    track_release(&tracks[first_track]);
    num_tracks--;
    first_track = (num_tracks > 0) ? (first_track + 1) % TRACKS_MAX : 0;
    finished_here++;
    finished = (track_gen << 16) | (finished_here & 0xFFFF);
}

// Returns 1 when parsed, 0 when more data is needed, -1 when not playable.
static int track_parse(Track* t) {
    const uint8_t* d = t->data;
    const size_t have = t->loaded;
    if (have < 0x38) {
        return have >= t->size ? -1 : 0;
    }
    if (d[0] != 0x80 || d[1] != 0x00) {
        return -1;
    }
    const uint32_t copyright = be16(d + 2);
    if (copyright < 2 || copyright + 4 > t->size) {
        return -1;
    }
    if (copyright + 4 > have) {
        return 0;
    }
    if (memcmp(d + copyright - 2, "(c)CRI", 6) != 0) {
        return -1;
    }
    if (d[4] != 3 || d[5] != 18 || d[6] != 4 || d[7] == 0 || d[7] > 2) {
        return -1; // standard ADX, 18-byte blocks, 4-bit samples, mono or stereo
    }
    t->channels = d[7];
    t->data_offset = copyright + 4;
    const uint32_t rate = be32(d + 8);
    t->total = be32(d + 12);
    const uint32_t highpass = be16(d + 16);
    const unsigned version = d[18];

    bool loop_enabled = false;
    if (version == 3) {
        loop_enabled = be16(d + 0x16) == 1;
        if (loop_enabled) {
            t->loop_begin = be32(d + 0x1C);
            t->loop_end = be32(d + 0x24);
        }
    } else if (version == 4) {
        loop_enabled = be32(d + 0x24) == 1;
        if (loop_enabled) {
            t->loop_begin = be32(d + 0x28);
            t->loop_end = be32(d + 0x30);
        }
    } else {
        return -1;
    }
    if (loop_enabled && (t->loop_end <= t->loop_begin || t->loop_end > t->total)) {
        loop_enabled = false;
    }
    if (!loop_enabled) {
        t->loop = false;
    }

    const double a = sqrt(2.0) - cos(2.0 * M_PI * ((double)highpass / (double)(rate ? rate : ADX_RATE)));
    const double b = sqrt(2.0) - 1.0;
    const double c = (a - sqrt((a + b) * (a - b))) / b;
    t->coef1 = (int32_t)floor(c * 2.0 * 8192.0);
    t->coef2 = (int32_t)floor(-(c * c) * 8192.0);
    t->index = 0;
    memset(t->hist, 0, sizeof(t->hist));
    memset(t->loop_hist, 0, sizeof(t->loop_hist));
    t->parsed = true;
    return 1;
}

static bool track_finished(const Track* t) {
    return t->parsed && !t->loop && t->index >= t->total;
}

// Decodes up to `frames` stereo frames (interleaved) from the loaded part of the file.
static uint32_t track_decode(Track* t, s16* out, uint32_t frames) {
    const int ch = t->channels;
    const size_t frame_bytes = 18u * (size_t)ch;
    uint32_t n = 0;

    while (n < frames) {
        if (t->loop && t->index == t->loop_end) {
            t->index = t->loop_begin;
            memcpy(t->hist, t->loop_hist, sizeof(t->hist));
        }
        if (t->index >= t->total) {
            break;
        }
        if (t->loop && t->index == t->loop_begin) {
            memcpy(t->loop_hist, t->hist, sizeof(t->hist));
        }

        const uint32_t block = t->index / 32;
        const uint32_t pos = t->index % 32;
        const size_t base = t->data_offset + (size_t)block * frame_bytes;
        if (base + frame_bytes > t->size) {
            t->index = t->total; // truncated file
            t->loop = false;
            break;
        }
        if (base + frame_bytes > t->loaded) {
            break; // not loaded yet
        }

        s16 smp[2];
        for (int c = 0; c < ch; c++) {
            const uint8_t* blk = t->data + base + 18u * (size_t)c;
            const int32_t scale = be16(blk);
            const uint8_t byte = blk[2 + pos / 2];
            int32_t err = (pos & 1) ? (byte & 0xF) : (byte >> 4);
            if (err & 8) {
                err -= 16;
            }
            int32_t s = err * scale + ((t->coef1 * t->hist[c][0] + t->coef2 * t->hist[c][1]) >> 13);
            t->hist[c][1] = t->hist[c][0];
            t->hist[c][0] = s;
            if (s > 32767) s = 32767;
            if (s < -32768) s = -32768;
            smp[c] = (s16)s;
        }
        out[0] = smp[0];
        out[1] = (ch == 2) ? smp[1] : smp[0];
        out += 2;
        t->index++;
        n++;
    }
    return n;
}

static void take_commands(void) {
    while (cmd_r != cmd_w) {
        BARRIER();
        const Command c = cmds[cmd_r % CMD_MAX];
        BARRIER();
        cmd_r++;

        if (c.gen != gen) {
            if (c.owned) {
                give_back(c.data); // queued before a stop
            }
            continue;
        }
        if (c.gen != track_gen) {
            drop_all_tracks();
            track_gen = c.gen;
            finished_here = 0;
        }
        if (num_tracks >= TRACKS_MAX) {
            if (c.owned) {
                give_back(c.data);
            }
            continue;
        }
        Track* t = &tracks[(first_track + num_tracks) % TRACKS_MAX];
        memset(t, 0, sizeof(*t));
        t->data = c.data;
        t->size = c.size;
        t->loaded = c.streamed ? 0 : c.size;
        t->file_offset = c.file_offset;
        t->streamed = c.streamed;
        t->owned = c.owned;
        t->loop = c.loop;
        num_tracks++;
    }
    if (track_gen != gen) {
        drop_all_tracks(); // stopped with nothing new queued
        track_gen = gen;
        finished_here = 0;
    }
}

// Reads one piece of the first queued track that still needs data. Returns true if it read something.
static bool load_one_chunk(void) {
    for (int i = 0; i < num_tracks; i++) {
        Track* t = &tracks[(first_track + i) % TRACKS_MAX];
        if (!t->streamed || t->loaded >= t->size) {
            continue;
        }
        if (music_file == NULL) {
            t->size = t->loaded;
            return false;
        }
        size_t want = t->size - t->loaded;
        if (want > LOAD_CHUNK) {
            want = LOAD_CHUNK;
        }
        size_t got = 0;
        if (fseek(music_file, (long)(t->file_offset + t->loaded), SEEK_SET) == 0) {
            got = fread(t->data + t->loaded, 1, want, music_file);
        }
        if (got == 0) {
            t->size = t->loaded; // read error: the file ends here
        }
        t->loaded += got;
        return got != 0;
    }
    return false;
}

// Decodes into the ring until QUEUE_TARGET frames are queued, or until the data runs out.
static void fill_ring(void) {
    while (num_tracks > 0) {
        if (track_gen != gen || cmd_r != cmd_w) {
            return; // a stop or a new request came in: handle it first
        }
        const uint32_t queued = ring_w - ring_r;
        if (queued >= QUEUE_TARGET) {
            return;
        }
        Track* t = &tracks[first_track];
        if (!t->parsed) {
            const int r = track_parse(t);
            if (r < 0) {
                pop_first_track(); // not playable: skip it
                continue;
            }
            if (r == 0) {
                return; // header not loaded yet
            }
        }
        uint32_t want = QUEUE_TARGET - queued;
        const uint32_t wpos = ring_w % RING_FRAMES;
        if (want > RING_FRAMES - wpos) {
            want = RING_FRAMES - wpos; // up to the end of the ring; the next pass continues at its start
        }
        const uint32_t got = track_decode(t, &ring[wpos * 2], want);

        // Publish only if no stop happened meanwhile (ADX_Stop clears the ring with interrupts off).
        BARRIER();
        const u32 level = IRQ_Disable();
        const bool current = (track_gen == gen);
        if (current) {
            ring_w += got;
        }
        IRQ_Restore(level);
        if (!current) {
            return;
        }

        if (track_finished(t)) {
            pop_first_track();
        } else if (got == 0) {
            return;
        }
    }
}

static void* music_main(void* arg) {
    (void)arg;
    for (;;) {
        LWP_SemWait(music_sem);
        take_commands();
        fill_ring();
        // Load while there is something to load, refilling the ring between pieces.
        while (load_one_chunk()) {
            take_commands();
            fill_ring();
        }
    }
    return NULL;
}

// ================================================================ audio thread

void ADX_Mix(short* out, int frames) {
    if (!inited) {
        return;
    }
    if (!paused) {
        const uint32_t avail = ring_w - ring_r;
        const uint32_t n = (uint32_t)frames < avail ? (uint32_t)frames : avail;
        uint32_t r = ring_r;
        const int32_t g = gain_q12;
        for (uint32_t i = 0; i < n; i++) {
            const s16* src = &ring[(r % RING_FRAMES) * 2];
            const int32_t l = out[0] + ((src[0] * g) >> 12);
            const int32_t rr = out[1] + ((src[1] * g) >> 12);
            out[0] = (short)(l > 32767 ? 32767 : (l < -32768 ? -32768 : l));
            out[1] = (short)(rr > 32767 ? 32767 : (rr < -32768 ? -32768 : rr));
            out += 2;
            r++;
        }
        BARRIER();
        ring_r = r;
    }
    LWP_SemPost(music_sem); // let the music thread top the ring up
}

// ================================================================ game thread

static void send_command(const Command* c) {
    if (cmd_w - cmd_r >= CMD_MAX) {
        SDL_Log("[SND] music command queue full");
        if (c->owned) {
            free(c->data);
        }
        return;
    }
    cmds[cmd_w % CMD_MAX] = *c;
    BARRIER();
    cmd_w++;
    queued_count++;
    has_tracks = true;
    LWP_SemPost(music_sem);
}

static void queue_file(int file_id, bool loop) {
    uint32_t offset, size;
    const char* path;
    if (!AFS_WiiGetEntry((size_t)file_id, &offset, &size, &path)) {
        return;
    }
    uint8_t* data = (uint8_t*)malloc(size);
    if (data == NULL) {
        SDL_Log("[SND] out of memory for ADX file %d (%u bytes)", file_id, (unsigned)size);
        return;
    }
    const Command c = { .gen = gen, .data = data, .size = size, .file_offset = offset, .streamed = true,
                        .owned = true, .loop = loop };
    send_command(&c);
}

void ADX_ProcessTracks() {
    // Free the buffers the music thread is done with.
    while (free_r != free_w) {
        BARRIER();
        free(free_q[free_r % FREE_MAX]);
        BARRIER();
        free_r++;
    }
}

void ADX_Init() {
    if (inited) {
        return;
    }
    uint32_t offset, size;
    const char* path;
    if (AFS_WiiGetEntry(0, &offset, &size, &path)) {
        music_file = fopen(path, "rb");
        if (music_file != NULL) {
            setvbuf(music_file, NULL, _IONBF, 0); // reads go straight into the track buffers; no stdio buffer
        }
    }
    if (music_file == NULL) {
        SDL_Log("[SND] could not open the AFS file for music");
    }
    LWP_SemInit(&music_sem, 0, 0x7FFFFFFF);
    LWP_CreateThread(&music_thread, music_main, NULL, music_stack, sizeof(music_stack), MUSIC_PRIO);
    paused = true;
    inited = true;
}

void ADX_Exit() {
    ADX_Stop();
}

void ADX_Stop() {
    if (!inited) {
        return;
    }
    paused = true;
    const u32 level = IRQ_Disable(); // no producer or consumer runs while the generation and the ring change
    gen++;
    ring_w = ring_r;
    IRQ_Restore(level);
    queued_count = 0;
    has_tracks = false;
    LWP_SemPost(music_sem);
}

int ADX_IsPaused() {
    return !inited || paused;
}

void ADX_Pause(int pause) {
    if (inited) {
        paused = pause != 0;
    }
}

void ADX_StartSeamless() {
    ADX_Pause(0);
}

void ADX_StartMem(void* buf, size_t size) {
    if (!inited) {
        return;
    }
    ADX_Stop();
    const Command c = { .gen = gen, .data = (uint8_t*)buf, .size = size, .streamed = false, .owned = false,
                        .loop = true };
    send_command(&c);
}

int ADX_GetNumFiles() {
    if (!inited) {
        return 0;
    }
    const uint32_t f = finished;
    const uint32_t done = ((f >> 16) == (gen & 0xFFFF)) ? (f & 0xFFFF) : 0;
    return (int)(queued_count - done);
}

void ADX_EntryAfs(int file_id) {
    if (inited) {
        queue_file(file_id, false);
    }
}

void ADX_ResetEntry() {
    // Always called after ADX_Stop, as in the PC version.
}

void ADX_StartAfs(int file_id) {
    if (!inited) {
        return;
    }
    ADX_Stop();
    queue_file(file_id, true);
}

void ADX_SetOutVol(int volume) {
    // volume is in tenths of a dB
    float gain = powf(10.0f, (float)volume / 200.0f);
    if (gain > 8.0f) {
        gain = 8.0f;
    }
    gain_q12 = (int32_t)(gain * 4096.0f);
}

ADXState ADX_GetState() {
    if (!inited || !has_tracks) {
        return ADX_STATE_STOP;
    }
    if (ring_w == ring_r && ADX_GetNumFiles() <= 0) { // everything played (a track still loading is not the end)
        return ADX_STATE_PLAYEND;
    }
    return paused ? ADX_STATE_STOP : ADX_STATE_PLAYING;
}

#endif // CRS_APP_DRIVER_WII
