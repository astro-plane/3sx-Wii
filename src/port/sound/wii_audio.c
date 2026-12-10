// Wii sound output: replaces the SDL audio device of the PC build.
//  * A thread at higher priority than the game mixes 512-frame (10.7 ms) blocks of 48 kHz stereo audio. The audio
//    interface's DMA interrupt queues the next block and wakes the thread to fill the block after it. Three buffers:
//    one playing, one queued, one being filled.
//  * The real SDL_Mutex used by the sound code (the compat header's mutex was a no-op stub; the mixer thread and the
//    game now share the SPU and voice state, so it has to lock for real).
//  * Byte-swapping of the compiled-in little-endian sound tables (PHD banks, SPU map).
#if CRS_APP_DRIVER_WII

#include "port/sound/wii_audio.h"

#include <SDL3/SDL.h>
#include <gccore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- SDL_Mutex

struct SDL_Mutex {
    mutex_t m;
};

SDL_Mutex* SDL_CreateMutex(void) {
    SDL_Mutex* m = (SDL_Mutex*)calloc(1, sizeof(SDL_Mutex));
    if (m != NULL && LWP_MutexInit(&m->m, true) != 0) {
        free(m);
        return NULL;
    }
    return m;
}

void SDL_LockMutex(SDL_Mutex* m) {
    if (m != NULL) {
        LWP_MutexLock(m->m);
    }
}

void SDL_UnlockMutex(SDL_Mutex* m) {
    if (m != NULL) {
        LWP_MutexUnlock(m->m);
    }
}

void SDL_DestroyMutex(SDL_Mutex* m) {
    if (m != NULL) {
        LWP_MutexDestroy(m->m);
        free(m);
    }
}

// ---------------------------------------------------------------- output

#define AUDIO_FRAMES 512 // stereo frames per DMA block: 2048 bytes, 10.7 ms at 48 kHz
#define AUDIO_BUFFERS 3
#define AUDIO_THREAD_PRIO 80 // above the game's main thread (64)

static s16 audio_buf[AUDIO_BUFFERS][AUDIO_FRAMES * 2] ATTRIBUTE_ALIGN(32);
static volatile int audio_play; // index of the block most recently queued to the audio interface
static lwpq_t audio_queue;
static lwp_t audio_thread;
static u8 audio_stack[64 * 1024] ATTRIBUTE_ALIGN(32);
static bool audio_started;

static void audio_dma_done(void) {
    // The block queued last time has started playing: queue the next one (filled during the previous period).
    audio_play = (audio_play + 1) % AUDIO_BUFFERS;
    AUDIO_InitDMA((u32)audio_buf[audio_play], sizeof(audio_buf[0]));
    LWP_ThreadSignal(audio_queue);
}

static void* audio_thread_main(void* arg) {
    (void)arg;
    for (;;) {
        LWP_ThreadSleep(audio_queue);
        // The block after the queued one finished playing a period ago: refill it.
        const int target = (audio_play + 1) % AUDIO_BUFFERS;
        s16* out = audio_buf[target];
        SPU_Mix(out, AUDIO_FRAMES);
        ADX_Mix(out, AUDIO_FRAMES);
        DCFlushRange(out, sizeof(audio_buf[0]));
    }
    return NULL;
}

void Wii_AudioStart(void) {
    if (audio_started) {
        return;
    }
    audio_started = true;

    memset(audio_buf, 0, sizeof(audio_buf));
    DCFlushRange(audio_buf, sizeof(audio_buf));

    AUDIO_Init(NULL);
    AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    LWP_InitQueue(&audio_queue);
    LWP_CreateThread(&audio_thread, audio_thread_main, NULL, audio_stack, sizeof(audio_stack), AUDIO_THREAD_PRIO);

    audio_play = 0;
    AUDIO_RegisterDMACallback(audio_dma_done);
    AUDIO_InitDMA((u32)audio_buf[0], sizeof(audio_buf[0]));
    AUDIO_StartDMA();
    SDL_Log("[SND] audio output started: 48 kHz stereo, %d-frame blocks", AUDIO_FRAMES);
}

// ---------------------------------------------------------------- sound table byte order

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__

extern s8 SpuMap[80];
extern s8 PHD_SE[5088];
extern s8 PHD_PL00[1024], PHD_PL01[944], PHD_PL02[944], PHD_PL03[912], PHD_PL04[992], PHD_PL05[1024];
extern s8 PHD_PL06[1328], PHD_PL07[944], PHD_PL08[1248], PHD_PL09[992], PHD_PL10[1072], PHD_PL11[1024];
extern s8 PHD_PL12[1152], PHD_PL13[1072], PHD_PL14[912], PHD_PL15[1328], PHD_PL16[1440], PHD_PL17[864];
extern s8 PHD_PL18[1072], PHD_PL19[1024];

static void sw16(uint8_t* b, size_t off, size_t size) {
    if (off + 2 <= size) {
        uint16_t v;
        memcpy(&v, b + off, 2);
        v = __builtin_bswap16(v);
        memcpy(b + off, &v, 2);
    }
}

static void sw32(uint8_t* b, size_t off, size_t size) {
    if (off + 4 <= size) {
        uint32_t v;
        memcpy(&v, b + off, 4);
        v = __builtin_bswap32(v);
        memcpy(b + off, &v, 4);
    }
}

static uint32_t rd32(const uint8_t* b, size_t off) {
    uint32_t v;
    memcpy(&v, b + off, 4);
    return v;
}

// PHD sound bank (layout from structs.h: _ps2_head_chunk, _ps2_prog_chunk, ...). Tags are byte strings and stay.
static bool fixup_phd(uint8_t* b, size_t size) {
    if (size < 32 || memcmp(b, "Head", 4) != 0) {
        return false;
    }
    for (size_t o = 4; o < 32; o += 4) {
        sw32(b, o, size);
    }
    const uint32_t prog = rd32(b, 20), smpl = rd32(b, 24), vagi = rd32(b, 28);
    if (prog + 16 > size || smpl + 16 > size || vagi + 16 > size || memcmp(b + prog, "Prog", 4) != 0 ||
        memcmp(b + smpl, "Smpl", 4) != 0 || memcmp(b + vagi, "Vagi", 4) != 0) {
        return false;
    }

    // Program chunk: header, (maxProgNum + 1) offsets (0xFFFFFFFF = none), then program params, each 8 bytes
    // (u8 nSplit, effect, vol, pan, trans, fine, u16 reserved) followed by nSplit 14-byte split blocks
    // (u8 prio, effect, lowKey, highKey, u16 bendLow, u16 bendHigh, s8 vol, pan, trans, fine, u16 sampleIndex).
    for (size_t o = 4; o < 16; o += 4) {
        sw32(b, prog + o, size);
    }
    const uint32_t nprog = rd32(b, prog + 8) + 1;
    uint32_t done[256];
    int ndone = 0;
    for (uint32_t i = 0; i < nprog && prog + 16 + 4 * i + 4 <= size; i++) {
        sw32(b, prog + 16 + 4 * i, size);
        const uint32_t off = rd32(b, prog + 16 + 4 * i);
        if (off == 0xFFFFFFFFu || prog + off + 8 > size) {
            continue;
        }
        bool seen = false;
        for (int k = 0; k < ndone; k++) {
            seen |= (done[k] == off);
        }
        if (seen) {
            continue;
        }
        if (ndone < 256) {
            done[ndone++] = off;
        }
        const size_t p = prog + off;
        sw16(b, p + 6, size);
        const unsigned nsplit = b[p];
        for (unsigned s = 0; s < nsplit; s++) {
            const size_t sb = p + 8 + 14 * s;
            sw16(b, sb + 4, size);
            sw16(b, sb + 6, size);
            sw16(b, sb + 12, size);
        }
    }

    // Sample chunk: header, (maxSmplNum + 1) 12-byte params (u16 ADSR1, u16 ADSR2, 6 bytes, u16 vagiIndex).
    for (size_t o = 4; o < 16; o += 4) {
        sw32(b, smpl + o, size);
    }
    const uint32_t nsmpl = rd32(b, smpl + 8) + 1;
    for (uint32_t i = 0; i < nsmpl; i++) {
        const size_t e = smpl + 16 + 12 * i;
        sw16(b, e + 0, size);
        sw16(b, e + 2, size);
        sw16(b, e + 10, size);
    }

    // VAG info chunk: header, (maxVagInfoNum + 1) params of four 32-bit fields.
    for (size_t o = 4; o < 16; o += 4) {
        sw32(b, vagi + o, size);
    }
    const uint32_t nvag = rd32(b, vagi + 8) + 1;
    for (uint32_t i = 0; i < nvag; i++) {
        for (size_t o = 0; o < 16; o += 4) {
            sw32(b, vagi + 16 + 16 * i + o, size);
        }
    }
    return true;
}

void Wii_FixupSoundTables(void) {
    static bool done;
    if (done) {
        return;
    }
    done = true;

    // SPU map: 8-byte tag, then u32 NumPages, u32 dummy, and one page of 16 u32 bank sizes.
    for (size_t o = 8; o < sizeof(SpuMap); o += 4) {
        sw32((uint8_t*)SpuMap, o, sizeof(SpuMap));
    }

    struct {
        s8* data;
        size_t size;
    } const banks[] = {
        { PHD_SE, sizeof(PHD_SE) },     { PHD_PL00, sizeof(PHD_PL00) }, { PHD_PL01, sizeof(PHD_PL01) },
        { PHD_PL02, sizeof(PHD_PL02) }, { PHD_PL03, sizeof(PHD_PL03) }, { PHD_PL04, sizeof(PHD_PL04) },
        { PHD_PL05, sizeof(PHD_PL05) }, { PHD_PL06, sizeof(PHD_PL06) }, { PHD_PL07, sizeof(PHD_PL07) },
        { PHD_PL08, sizeof(PHD_PL08) }, { PHD_PL09, sizeof(PHD_PL09) }, { PHD_PL10, sizeof(PHD_PL10) },
        { PHD_PL11, sizeof(PHD_PL11) }, { PHD_PL12, sizeof(PHD_PL12) }, { PHD_PL13, sizeof(PHD_PL13) },
        { PHD_PL14, sizeof(PHD_PL14) }, { PHD_PL15, sizeof(PHD_PL15) }, { PHD_PL16, sizeof(PHD_PL16) },
        { PHD_PL17, sizeof(PHD_PL17) }, { PHD_PL18, sizeof(PHD_PL18) }, { PHD_PL19, sizeof(PHD_PL19) },
    };
    int ok = 0;
    for (size_t i = 0; i < sizeof(banks) / sizeof(banks[0]); i++) {
        ok += fixup_phd((uint8_t*)banks[i].data, banks[i].size);
    }
    SDL_Log("[SND] sound tables swapped: %d of %d banks", ok, (int)(sizeof(banks) / sizeof(banks[0])));
}

#else

void Wii_FixupSoundTables(void) {}

#endif

#endif // CRS_APP_DRIVER_WII
