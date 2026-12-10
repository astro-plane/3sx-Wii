// Minimal stand-in for <SDL3/SDL.h> on devkitPPC.
// Add src/platform/app/wii/compat to the include path for the Wii build ONLY.
// Covers the utility subset (memory, strings, math, byte order, simple file/memory IO).
// NOT covered on purpose: windows, GPU, gamepads, audio, storage/paths, dialogs, scancodes.
// Code that needs those must get a Wii implementation or be excluded.
#ifndef WII_SDL_COMPAT_H
#define WII_SDL_COMPAT_H

#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef uint8_t Uint8;
typedef int8_t Sint8;
typedef uint16_t Uint16;
typedef int16_t Sint16;
typedef uint32_t Uint32;
typedef int32_t Sint32;
typedef uint64_t Uint64;
typedef int64_t Sint64;

#define SDL_MIN_SINT16 (-32768)
#define SDL_MAX_SINT16 32767
#define SDL_PI_D 3.141592653589793238462643383279502884

#define SDL_arraysize(a) (sizeof(a) / sizeof((a)[0]))
#define SDL_zero(x) memset(&(x), 0, sizeof(x))
#define SDL_zerop(p) memset((p), 0, sizeof(*(p)))
#define SDL_zeroa(a) memset((a), 0, sizeof(a))
#define SDL_copyp(d, s) memcpy((d), (s), sizeof(*(d)))
#define SDL_min(a, b) (((a) < (b)) ? (a) : (b))
#define SDL_max(a, b) (((a) > (b)) ? (a) : (b))
#define SDL_clamp(x, lo, hi) (((x) < (lo)) ? (lo) : (((x) > (hi)) ? (hi) : (x)))
#define SDL_assert(c) assert(c)

#define SDL_malloc malloc
#define SDL_calloc calloc
#define SDL_realloc realloc
#define SDL_free free
#define SDL_memcpy memcpy
#define SDL_memmove memmove
#define SDL_memset memset
#define SDL_strlen strlen
#define SDL_strcmp strcmp
#define SDL_strncmp strncmp
#define SDL_strrchr strrchr
#define SDL_strtol strtol
#define SDL_atoi atoi
#define SDL_strtok_r strtok_r
#define SDL_snprintf snprintf
#define SDL_vsnprintf vsnprintf
#define SDL_qsort qsort
#define SDL_isspace isspace
#define SDL_isdigit isdigit
#define SDL_isalpha isalpha
#define SDL_isupper isupper
#define SDL_abs abs
#define SDL_floor floor
#define SDL_floorf floorf
#define SDL_fabsf fabsf
#define SDL_sqrt sqrt
#define SDL_cos cos

static inline char* SDL_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = (char*)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static inline size_t SDL_strlcpy(char* dst, const char* src, size_t n) {
    size_t l = strlen(src);
    if (n) {
        size_t c = l >= n ? n - 1 : l;
        memcpy(dst, src, c);
        dst[c] = 0;
    }
    return l;
}

static inline int SDL_vasprintf(char** out, const char* fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) { *out = NULL; return -1; }
    *out = (char*)malloc((size_t)n + 1);
    if (!*out) return -1;
    return vsnprintf(*out, (size_t)n + 1, fmt, ap);
}

static inline int SDL_asprintf(char** out, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = SDL_vasprintf(out, fmt, ap);
    va_end(ap);
    return n;
}

// ---- byte order (works on either endianness) ----
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define SDL_Swap16BE(x) ((Uint16)(x))
#define SDL_Swap32BE(x) ((Uint32)(x))
#define SDL_Swap16LE(x) __builtin_bswap16((Uint16)(x))
#define SDL_Swap32LE(x) __builtin_bswap32((Uint32)(x))
#else
#define SDL_Swap16BE(x) __builtin_bswap16((Uint16)(x))
#define SDL_Swap32BE(x) __builtin_bswap32((Uint32)(x))
#define SDL_Swap16LE(x) ((Uint16)(x))
#define SDL_Swap32LE(x) ((Uint32)(x))
#endif

// ---- logging / errors ----
#define SDL_LOG_CATEGORY_APPLICATION 0
#define SDL_LOG_PRIORITY_DEBUG 2
// Bring-up: every log line is flushed to the SD card so a crash still leaves a trail.
// After start-up the app sets wii_log_sync to 0: lines are then buffered and written by the app every few seconds,
// because a synced SD write per line costs several milliseconds.
#ifdef __cplusplus
extern "C" int wii_log_sync;
#else
extern int wii_log_sync;
#endif
static inline void sdl_compat_sync(void) {
    if (wii_log_sync) { fflush(stdout); fsync(fileno(stdout)); }
}
static inline void SDL_Log(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); putchar('\n'); sdl_compat_sync();
}
static inline void SDL_LogMessage(int cat, int prio, const char* fmt, ...) {
    (void)cat; (void)prio;
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); putchar('\n'); sdl_compat_sync();
}
#define SDL_LogDebug(cat, ...) SDL_Log(__VA_ARGS__)
#define SDL_LogCritical(cat, ...) SDL_Log(__VA_ARGS__)

static char sdl_compat_err[256];
static inline const char* SDL_GetError(void) { return sdl_compat_err; }
static inline bool SDL_SetError(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(sdl_compat_err, sizeof(sdl_compat_err), fmt, ap); va_end(ap);
    return false;
}
static inline bool SDL_OutOfMemory(void) { return SDL_SetError("Out of memory"); }

// ---- mutex: single-threaded no-ops. Replace with LWP mutexes if audio gets its own thread. ----
// Real mutexes (LWP), implemented in port/sound/wii_audio.c: the audio thread shares the sound state with the game.
typedef struct SDL_Mutex SDL_Mutex;
#ifdef __cplusplus
extern "C" {
#endif
SDL_Mutex* SDL_CreateMutex(void);
void SDL_LockMutex(SDL_Mutex* m);
void SDL_UnlockMutex(SDL_Mutex* m);
void SDL_DestroyMutex(SDL_Mutex* m);
#ifdef __cplusplus
}
#endif

// ---- IOStream over FILE* or memory ----
typedef enum { SDL_IO_SEEK_SET = 0, SDL_IO_SEEK_CUR = 1, SDL_IO_SEEK_END = 2 } SDL_IOWhence;

typedef struct SDL_IOStream {
    FILE* f;
    uint8_t* mem;
    size_t size, pos;
} SDL_IOStream;

static inline SDL_IOStream* SDL_IOFromFile(const char* path, const char* mode) {
    FILE* f = fopen(path, mode);
    if (!f) { SDL_SetError("Couldn't open %s", path); return NULL; }
    SDL_IOStream* s = (SDL_IOStream*)calloc(1, sizeof(*s));
    s->f = f;
    return s;
}
static inline SDL_IOStream* SDL_IOFromMem(void* mem, size_t size) {
    SDL_IOStream* s = (SDL_IOStream*)calloc(1, sizeof(*s));
    s->mem = (uint8_t*)mem; s->size = size;
    return s;
}
static inline SDL_IOStream* SDL_IOFromConstMem(const void* mem, size_t size) {
    return SDL_IOFromMem((void*)mem, size);
}
static inline bool SDL_CloseIO(SDL_IOStream* s) {
    if (!s) return true;
    if (s->f) fclose(s->f);
    free(s);
    return true;
}
static inline size_t SDL_ReadIO(SDL_IOStream* s, void* buf, size_t n) {
    if (s->f) return fread(buf, 1, n, s->f);
    size_t left = s->size - s->pos;
    if (n > left) n = left;
    memcpy(buf, s->mem + s->pos, n);
    s->pos += n;
    return n;
}
static inline size_t SDL_WriteIO(SDL_IOStream* s, const void* buf, size_t n) {
    if (s->f) return fwrite(buf, 1, n, s->f);
    size_t left = s->size - s->pos;
    if (n > left) n = left;
    memcpy(s->mem + s->pos, buf, n);
    s->pos += n;
    return n;
}
static inline Sint64 SDL_SeekIO(SDL_IOStream* s, Sint64 off, int whence) {
    if (s->f) {
        if (fseek(s->f, (long)off, whence) != 0) return -1;
        return ftell(s->f);
    }
    Sint64 base = whence == SDL_IO_SEEK_SET ? 0 : whence == SDL_IO_SEEK_CUR ? (Sint64)s->pos : (Sint64)s->size;
    Sint64 p = base + off;
    if (p < 0 || p > (Sint64)s->size) return -1;
    s->pos = (size_t)p;
    return p;
}
static inline Sint64 SDL_GetIOSize(SDL_IOStream* s) {
    if (!s->f) return (Sint64)s->size;
    long cur = ftell(s->f);
    fseek(s->f, 0, SEEK_END);
    long end = ftell(s->f);
    fseek(s->f, cur, SEEK_SET);
    return end;
}

static inline bool SDL_ReadU8(SDL_IOStream* s, Uint8* v) { return SDL_ReadIO(s, v, 1) == 1; }
static inline bool SDL_ReadS8(SDL_IOStream* s, Sint8* v) { return SDL_ReadIO(s, v, 1) == 1; }
static inline bool SDL_ReadU16BE(SDL_IOStream* s, Uint16* v) {
    Uint8 b[2]; if (SDL_ReadIO(s, b, 2) != 2) return false; *v = (Uint16)((b[0] << 8) | b[1]); return true;
}
static inline bool SDL_ReadS16BE(SDL_IOStream* s, Sint16* v) { Uint16 u; bool r = SDL_ReadU16BE(s, &u); *v = (Sint16)u; return r; }
static inline bool SDL_ReadU32BE(SDL_IOStream* s, Uint32* v) {
    Uint8 b[4]; if (SDL_ReadIO(s, b, 4) != 4) return false;
    *v = ((Uint32)b[0] << 24) | ((Uint32)b[1] << 16) | ((Uint32)b[2] << 8) | b[3]; return true;
}
static inline bool SDL_ReadU32LE(SDL_IOStream* s, Uint32* v) {
    Uint8 b[4]; if (SDL_ReadIO(s, b, 4) != 4) return false;
    *v = ((Uint32)b[3] << 24) | ((Uint32)b[2] << 16) | ((Uint32)b[1] << 8) | b[0]; return true;
}
static inline bool SDL_WriteU8(SDL_IOStream* s, Uint8 v) { return SDL_WriteIO(s, &v, 1) == 1; }
static inline bool SDL_WriteS8(SDL_IOStream* s, Sint8 v) { return SDL_WriteIO(s, &v, 1) == 1; }
static inline bool SDL_WriteU16BE(SDL_IOStream* s, Uint16 v) { Uint8 b[2] = { (Uint8)(v >> 8), (Uint8)v }; return SDL_WriteIO(s, b, 2) == 2; }
static inline bool SDL_WriteU32BE(SDL_IOStream* s, Uint32 v) {
    Uint8 b[4] = { (Uint8)(v >> 24), (Uint8)(v >> 16), (Uint8)(v >> 8), (Uint8)v }; return SDL_WriteIO(s, b, 4) == 4;
}


// ---- paths / locale (fixed on Wii) ----
typedef struct SDL_Locale { const char* language; const char* country; } SDL_Locale;
static inline SDL_Locale** SDL_GetPreferredLocales(int* count) { if (count) *count = 0; return NULL; }
// Folder on the SD card with the repo's assets/ directory (glyphs.bmp, xbox_buttons.bmp). No trailing slash.
static inline const char* SDL_GetBasePath(void) { return "sd:/cps2/3sx"; }
static inline bool SDL_GetPathInfo(const char* path, void* info) {
    (void)info;
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

// Opaque types only so headers that mention them still parse; there is no storage backend on Wii.
typedef struct SDL_Storage SDL_Storage;
typedef Uint32 SDL_PropertiesID;

#endif // WII_SDL_COMPAT_H
