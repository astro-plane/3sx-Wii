// Wii (big-endian, libfat) implementation of the AFS reader declared in afs.h.
// Same behavior as afs.c, but uses stdio instead of SDL_IOStream and reads every
// multi-byte field byte by byte, so it is correct on big-endian PowerPC.
#if CRS_APP_DRIVER_WII

#include "port/io/afs.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gccore.h>

#define AFS_MAGIC_BYTES "AFS\0"
#define AFS_ATTRIBUTE_HEADER_SIZE 8
#define AFS_ATTRIBUTE_ENTRY_SIZE 48
#define AFS_MAX_NAME_LENGTH 32
#include "port/wii_endian.h"
#define MAX_REQUESTS 32

// Bring-up tracing: one synced line per AFS operation. Set to 0 once loading is stable.
#define AFS_TRACE 0
#if AFS_TRACE
static void afs_trace(const char* what, size_t file_num, size_t bytes) {
    printf("[AFS] %s file %u (%u bytes)\n", what, (unsigned)file_num, (unsigned)bytes);
    fflush(stdout);
    fsync(fileno(stdout));
}
#else
#define afs_trace(w, f, b) ((void)0)
#endif

typedef struct AFSEntry {
    uint32_t offset;
    uint32_t size;
    char name[AFS_MAX_NAME_LENGTH];
} AFSEntry;

typedef struct ReadRequest {
    bool initialized;
    size_t file_num;
    size_t bytes_to_read;
    size_t bytes_read;
    uint8_t* buf;
    AFSReadState state;
} ReadRequest;

static AFSEntry* entries = NULL;
static uint32_t entry_count = 0;
static FILE* stream = NULL;
static size_t read_chunk_size = 0;
static ReadRequest requests[MAX_REQUESTS];

// Reads run on a loader thread so a slow SD read never holds up a frame: the game sees the file as still loading and
// checks again next frame, as it did with the PS2's asynchronous disc reads. The thread has a lower priority than the
// game, so it only uses the CPU while the game waits for vsync (an SD read mostly sleeps in IOS anyway).
#define LOADER_PRIO 60
#define LOADER_CHUNK (32 * 1024)
static lwp_t loader_thread = LWP_THREAD_NULL;
static mutex_t req_lock;
static sem_t loader_sem; // work to do
static sem_t done_sem;   // a read step finished (for threads waiting in Stop/Close/ReadSync)
static volatile int busy = -1;   // request the loader is reading right now (outside the lock)
static volatile int waiters = 0; // threads blocked on done_sem
static volatile bool loader_quit = false;
static u8 loader_stack[32 * 1024] ATTRIBUTE_ALIGN(32);
static void* loader_main(void* arg);

static bool read_u32le(FILE* f, uint32_t* out) {
    uint8_t b[4];
    if (fread(b, 1, 4, f) != 4) {
        return false;
    }
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return true;
}

static bool valid_attributes(uint32_t off, uint32_t size, long file_size, uint32_t entries_end, uint32_t count) {
    if (off == 0 || size == 0) return false;
    if (size > (uint32_t)(file_size - (long)entries_end)) return false;
    if (size < count * AFS_ATTRIBUTE_ENTRY_SIZE) return false;
    if (off < entries_end) return false;
    if (off > (uint32_t)(file_size - (long)size)) return false;
    return true;
}

static char afs_path[256];

// For the music streamer (port/sound/adx_wii.c), which reads files through its own FILE* on a background thread.
bool AFS_WiiGetEntry(size_t file_num, uint32_t* offset, uint32_t* size, const char** path) {
    if (file_num >= entry_count) return false;
    *offset = entries[file_num].offset;
    *size = entries[file_num].size;
    *path = afs_path;
    return true;
}

bool AFS_Init(const char* file_path, size_t chunk_size) {
    if (chunk_size == 0) return false;
    read_chunk_size = chunk_size;
    snprintf(afs_path, sizeof(afs_path), "%s", file_path);

    FILE* f = fopen(file_path, "rb");
    if (f == NULL) return false;

    char magic[4];
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, AFS_MAGIC_BYTES, 4) != 0) {
        fclose(f);
        return false;
    }

    if (!read_u32le(f, &entry_count) || entry_count == 0 || entry_count > 100000) {
        fclose(f);
        return false;
    }

    entries = calloc(entry_count, sizeof(AFSEntry));
    if (entries == NULL) {
        fclose(f);
        return false;
    }

    uint32_t start = 0, end = 0;
    for (uint32_t i = 0; i < entry_count; i++) {
        read_u32le(f, &entries[i].offset);
        read_u32le(f, &entries[i].size);
        if (entries[i].offset != 0) {
            if (start == 0) start = entries[i].offset;
            end = entries[i].offset + entries[i].size;
        }
    }

    fseek(f, 0, SEEK_END);
    long file_size = ftell(f);

    uint32_t attr_off = 0, attr_size = 0;
    bool has_attr = false;

    fseek(f, 8 + (long)entry_count * 8, SEEK_SET);
    read_u32le(f, &attr_off);
    read_u32le(f, &attr_size);
    has_attr = valid_attributes(attr_off, attr_size, file_size, end, entry_count);

    if (!has_attr && start >= AFS_ATTRIBUTE_HEADER_SIZE) {
        fseek(f, (long)start - AFS_ATTRIBUTE_HEADER_SIZE, SEEK_SET);
        read_u32le(f, &attr_off);
        read_u32le(f, &attr_size);
        has_attr = valid_attributes(attr_off, attr_size, file_size, end, entry_count);
    }

    if (has_attr) {
        for (uint32_t i = 0; i < entry_count; i++) {
            if (entries[i].offset == 0) continue;
            fseek(f, (long)attr_off + (long)i * AFS_ATTRIBUTE_ENTRY_SIZE, SEEK_SET);
            fread(entries[i].name, 1, AFS_MAX_NAME_LENGTH - 1, f);
            entries[i].name[AFS_MAX_NAME_LENGTH - 1] = '\0';
        }
    }

    stream = f;
    LWP_MutexInit(&req_lock, false);
    LWP_SemInit(&loader_sem, 0, 1000000);
    LWP_SemInit(&done_sem, 0, 1000000);
    loader_quit = false;
    LWP_CreateThread(&loader_thread, loader_main, NULL, loader_stack, sizeof(loader_stack), LOADER_PRIO);
    return true;
}

void AFS_Finish() {
    if (loader_thread != LWP_THREAD_NULL) {
        loader_quit = true;
        LWP_SemPost(loader_sem);
        LWP_JoinThread(loader_thread, NULL);
        loader_thread = LWP_THREAD_NULL;
    }
    if (stream) fclose(stream);
    stream = NULL;
    free(entries);
    entries = NULL;
    entry_count = 0;
    memset(requests, 0, sizeof(requests));
}

size_t AFS_GetFileCount() {
    return entry_count;
}

size_t AFS_GetSize(size_t file_num) {
    return file_num < entry_count ? entries[file_num].size : 0;
}

unsigned g_wii_afs_bytes; // bytes read from the card (profiling; read by the app loop)
unsigned long long g_wii_afs_ticks; // time spent in card reads
unsigned g_wii_afs_slow, g_wii_afs_longest_us; // reads over 4 ms, and the longest read, since the last report
unsigned long long Wii_Ticks(void);
unsigned Wii_TicksToUs(unsigned long long t);

// Wake every thread waiting for a read step to finish. Called with req_lock held.
static void wake_waiters(void) {
    while (waiters > 0) {
        waiters--;
        LWP_SemPost(done_sem);
    }
}

// Block until the loader finishes its current step. Called with req_lock held; returns with it held.
static void wait_for_loader(void) {
    waiters++;
    LWP_MutexUnlock(req_lock);
    LWP_SemWait(done_sem);
    LWP_MutexLock(req_lock);
}

static void* loader_main(void* arg) {
    (void)arg;
    while (!loader_quit) {
        LWP_SemWait(loader_sem);
        for (;;) {
            if (loader_quit) break;
            // pick one request that still needs data
            LWP_MutexLock(req_lock);
            int pick = -1;
            for (int i = 0; i < MAX_REQUESTS; i++) {
                if (requests[i].initialized && requests[i].state == AFS_READ_STATE_READING) {
                    pick = i;
                    break;
                }
            }
            if (pick < 0) {
                wake_waiters();
                LWP_MutexUnlock(req_lock);
                break;
            }
            ReadRequest* r = &requests[pick];
            const size_t file_num = r->file_num;
            const size_t done = r->bytes_read;
            const size_t want = r->bytes_to_read < LOADER_CHUNK ? r->bytes_to_read : LOADER_CHUNK;
            uint8_t* dst = r->buf + done;
            busy = pick; // Stop/Close of this request wait for us, so its buffer stays valid while we read
            LWP_MutexUnlock(req_lock);

            const unsigned long long t0 = Wii_Ticks();
            fseek(stream, (long)(entries[file_num].offset + done), SEEK_SET);
            const size_t got = fread(dst, 1, want, stream);
            const unsigned long long dt = Wii_Ticks() - t0;
            const unsigned us = Wii_TicksToUs(dt);
            g_wii_afs_ticks += dt;
            if (us > 4000) g_wii_afs_slow++;
            if (us > g_wii_afs_longest_us) g_wii_afs_longest_us = us;
            g_wii_afs_bytes += (unsigned)got;

            const bool last = (got == want) && (r->bytes_to_read == want);
            if (last) {
                Wii_FixupFile(file_num, r->buf, entries[file_num].size); // byte swapping also stays off the game thread
            }

            LWP_MutexLock(req_lock);
            if (r->state == AFS_READ_STATE_READING) {
                r->bytes_read += got;
                r->bytes_to_read -= got;
                if (got < want) {
                    r->state = AFS_READ_STATE_ERROR;
                } else if (r->bytes_to_read == 0) {
                    r->state = AFS_READ_STATE_FINISHED;
                }
            }
            busy = -1;
            wake_waiters();
            LWP_MutexUnlock(req_lock);
        }
    }
    return NULL;
}

void AFS_RunServer() {
    // the loader thread does the reading; just make sure it is awake if anything is pending
    for (int i = 0; i < MAX_REQUESTS; i++) {
        if (requests[i].state == AFS_READ_STATE_READING) {
            LWP_SemPost(loader_sem);
            return;
        }
    }
}

AFSHandle AFS_Open(size_t file_num) {
    if (file_num >= entry_count) return AFS_NONE;

    LWP_MutexLock(req_lock);
    for (int i = 0; i < MAX_REQUESTS; i++) {
        if (!requests[i].initialized && busy != i) {
            requests[i] = (ReadRequest){ .initialized = true,
                                         .file_num = file_num,
                                         .bytes_to_read = entries[file_num].size,
                                         .state = AFS_READ_STATE_IDLE };
            LWP_MutexUnlock(req_lock);
            afs_trace("open", file_num, entries[file_num].size);
            return i;
        }
    }
    LWP_MutexUnlock(req_lock);
    return AFS_NONE;
}

void AFS_Read(AFSHandle h, void* buf) {
    ReadRequest* r = &requests[h];
    afs_trace("read", r->file_num, r->bytes_to_read);
    LWP_MutexLock(req_lock);
    while (busy == (int)h) wait_for_loader();
    r->buf = buf;
    r->state = (r->bytes_to_read == 0) ? AFS_READ_STATE_FINISHED : AFS_READ_STATE_READING;
    LWP_MutexUnlock(req_lock);
    LWP_SemPost(loader_sem);
}

void AFS_ReadSync(AFSHandle h, void* buf) {
    AFS_Read(h, buf);
    LWP_MutexLock(req_lock);
    while (requests[h].state == AFS_READ_STATE_READING) wait_for_loader();
    LWP_MutexUnlock(req_lock);
}

void AFS_Stop(AFSHandle h) {
    LWP_MutexLock(req_lock);
    while (busy == (int)h) wait_for_loader();
    requests[h].state = AFS_READ_STATE_IDLE;
    LWP_MutexUnlock(req_lock);
}

void AFS_Close(AFSHandle h) {
    afs_trace("close", requests[h].file_num, 0);
    LWP_MutexLock(req_lock);
    while (busy == (int)h) wait_for_loader();
    memset(&requests[h], 0, sizeof(ReadRequest));
    LWP_MutexUnlock(req_lock);
}

AFSReadState AFS_GetState(AFSHandle h) {
    return requests[h].state;
}

#endif // CRS_APP_DRIVER_WII
