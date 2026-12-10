// Wii app driver: start-up, main loop, frame timing and logging. Needs libogc + libfat (devkitPPC).
#if CRS_APP_DRIVER_WII
#ifndef _GNU_SOURCE
#define _GNU_SOURCE // fopencookie
#endif

#include "platform/app/wii/wii_app.h"
#include "platform/video/wii/wii_renderer.h"
#include "platform/app/wii/wii_input.h"
#include "main.h"
#include "port/io/resource.h"
#include "port/sound/adx.h"

#include <fat.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

// Assumed location on the SD card; change to match the launcher's layout.
#define WII_AFS_PATH "sd:/cps2/3sx/SF33RD.AFS"
#define WII_LOG_PATH "sd:/cps2/3sx/3sx.log"

static bool running = true;
static bool home_exit = false; // (HOME was pressed: go back to the launcher)
extern int WiiInput_HomePressed(void);
extern void Wii_ReturnToLauncher(void);

// Print and force the line onto the SD card (libfat caches writes until sync/close).
extern int g_wii_trace;
extern int g_wii_drawtrace;
extern void Wii_LogGameState(unsigned long frame);
// 1 during start-up (every line synced, so a crash leaves a trail); 0 once the game runs (lines buffered in memory and
// written to the card every 10 seconds, since a synced SD write costs several milliseconds).
int wii_log_sync = 1;
unsigned long long Wii_Ticks(void) { return gettime(); }
unsigned Wii_TicksToUs(unsigned long long t) { return (unsigned)ticks_to_microsecs(t); }
static void log_sync_now(void) {
    fflush(stdout);
    fsync(fileno(stdout));
}
static void wlog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    if (wii_log_sync) log_sync_now();
}

// Background log writer. Once the game runs, the game thread's stdout/stderr go into a memory ring (a memcpy per line);
// a low-priority thread writes the ring to the SD card and syncs it about once a second. The game thread never waits on
// the card for the log, which used to cost 75-126 ms frames.
#define LOG_RING (256 * 1024)
static char log_ring[LOG_RING];
static volatile u32 log_w, log_r; // running byte counts (wrap at 2^32)
static volatile u32 log_dropped;
static FILE* log_real;
static FILE* log_cookie;
static lwp_t log_thread = LWP_THREAD_NULL;
static volatile bool log_quit;
static u8 log_stack[16 * 1024] ATTRIBUTE_ALIGN(32);
static char log_real_buf[32 * 1024];

static ssize_t log_cookie_write(void* cookie, const char* buf, size_t n) {
    (void)cookie;
    const u32 w = log_w;
    if (n > LOG_RING - (w - log_r)) {
        log_dropped += (u32)n; // ring full: drop rather than stall the game
        return (ssize_t)n;
    }
    const u32 off = w % LOG_RING;
    const size_t first = (n < LOG_RING - off) ? n : (LOG_RING - off);
    memcpy(log_ring + off, buf, first);
    memcpy(log_ring, buf + first, n - first);
    __asm__ volatile("" ::: "memory");
    log_w = w + (u32)n;
    return (ssize_t)n;
}

static void log_drain(void) {
    u32 r = log_r;
    const u32 w = log_w;
    __asm__ volatile("" ::: "memory");
    while (r != w) {
        const u32 off = r % LOG_RING;
        u32 n = w - r;
        if (n > LOG_RING - off) n = LOG_RING - off;
        fwrite(log_ring + off, 1, n, log_real);
        r += n;
    }
    __asm__ volatile("" ::: "memory");
    log_r = r;
}

static void* log_main(void* arg) {
    (void)arg;
    u32 reported_drops = 0;
    while (!log_quit) {
        usleep(1000 * 1000);
        if (log_r != log_w || log_dropped != reported_drops) {
            log_drain();
            if (log_dropped != reported_drops) {
                fprintf(log_real, "[LOG] %u bytes of log dropped (ring full)\n", (unsigned)(log_dropped - reported_drops));
                reported_drops = log_dropped;
            }
            fflush(log_real);
            fsync(fileno(log_real));
        }
    }
    return NULL;
}

static void log_start_thread(void) {
    static const cookie_io_functions_t fns = { .read = NULL, .write = log_cookie_write, .seek = NULL, .close = NULL };
    fflush(stdout);
    fflush(stderr);
    FILE* c = fopencookie(NULL, "w", fns);
    if (c == NULL) {
        static char log_buf[64 * 1024];
        setvbuf(stdout, log_buf, _IOFBF, sizeof(log_buf)); // fallback: buffered, flushed by the main loop
        return;
    }
    setvbuf(c, NULL, _IOLBF, 1024);
    log_real = stdout;
    setvbuf(log_real, log_real_buf, _IOFBF, sizeof(log_real_buf));
    log_cookie = c;
    stdout = c;
    stderr = c;
    log_quit = false;
    LWP_CreateThread(&log_thread, log_main, NULL, log_stack, sizeof(log_stack), 30);
}

static void log_stop_thread(void) {
    if (log_thread == LWP_THREAD_NULL) return;
    log_quit = true;
    LWP_JoinThread(log_thread, NULL);
    log_thread = LWP_THREAD_NULL;
    fflush(log_cookie); // push the last partial line into the ring
    log_drain();
    stdout = log_real;
    setvbuf(stdout, NULL, _IONBF, 0);
}

// For fatal_error: stop the writer thread and put everything on the card before the program dies.
void Wii_LogShutdown(void) {
    log_stop_thread();
    fflush(stdout);
    fsync(fileno(stdout));
}

void WiiApp_Exit() {
    running = false;
}

static void on_reset(u32 irq, void* ctx) {
    (void)irq;
    (void)ctx;
    running = false;
}

static void on_power(void) {
    running = false;
}

int main(int argc, char** argv) {
    VIDEO_Init();
    WPAD_Init();
    PAD_Init();
    SYS_SetResetCallback(on_reset);
    SYS_SetPowerCallback(on_power);

    if (!fatInitDefault()) {
        printf("fatInitDefault failed\n");
        return 1;
    }

    // Everything the game prints goes to the SD card, unbuffered, so a crash still leaves a log.
    freopen(WII_LOG_PATH, "w", stdout);
    freopen(WII_LOG_PATH, "a", stderr);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    wlog("3SX Wii: start, build %s %s\n", __DATE__, __TIME__);

    // 16 KB per frame mirrors the PSP port; raise it if SD reads keep up.
    if (!Resource_Init(WII_AFS_PATH, 16 * 1024)) {
        wlog("Cannot open %s\n", WII_AFS_PATH);
        return 1;
    }

    wlog("AFS opened: %s\n", WII_AFS_PATH);
    WiiRenderer_Init();
    wlog("renderer ready\n");
    wlog("MEM1 free arena: %u KB, MEM2 free arena: %u KB\n",
         (unsigned)(((u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo()) / 1024),
         (unsigned)(((u32)SYS_GetArena2Hi() - (u32)SYS_GetArena2Lo()) / 1024));
    WiiInput_Init();
    wlog("input ready\n");
    wlog("calling Main_Init\n");
    Main_Init();
    wlog("game init done\n");
    log_start_thread();
    wii_log_sync = 0;

    unsigned long frames = 0;
    u64 window_start = gettime();
    u32 worst_ms = 0;
    unsigned long long step_t = 0, render_t = 0;

    while (running) {
        if (frames > 30 && WiiInput_HomePressed()) { // (not in the first half second: a button held from the launcher)
            home_exit = true;
            running = false;
            break;
        }
        const u64 frame_start = gettime();
        extern unsigned g_wii_tex_conv, g_wii_pal_conv, g_wii_afs_bytes;
        extern unsigned long long g_wii_conv_ticks, g_wii_vsync_ticks;
        const unsigned s_tex = g_wii_tex_conv, s_pal = g_wii_pal_conv, s_afs = g_wii_afs_bytes;
        extern unsigned long long g_wii_gpuwait_ticks;
        extern unsigned g_wii_gpu_timeouts;
        const unsigned long long s_conv = g_wii_conv_ticks, s_vs = g_wii_vsync_ticks, s_gw = g_wii_gpuwait_ticks;
        const unsigned s_gto = g_wii_gpu_timeouts;
        extern unsigned long long g_wii_afs_ticks, g_wii_decomp_ticks;
        extern unsigned g_wii_decomp_bytes;
        extern unsigned g_wii_tex_blocks, g_wii_tex_block_fallbacks;
        const unsigned s_blk = g_wii_tex_blocks, s_blkf = g_wii_tex_block_fallbacks;
        const unsigned long long s_afs_t = g_wii_afs_ticks, s_dec_t = g_wii_decomp_ticks;
        const unsigned s_dec_b = g_wii_decomp_bytes;
        if (frames < 5) wlog("frame %lu begin\n", frames + 1);
        {
            static long press_frame = -1;
            if (press_frame < 0 && (WiiInput_Bits(0) | WiiInput_Bits(1))) {
                press_frame = (long)frames;
                wlog("button pressed at frame %lu\n", frames);
            }
            static long last_press = -1;
            static unsigned prev_bits = 0;
            const unsigned now_bits = WiiInput_Bits(0) | WiiInput_Bits(1);
            if (now_bits && !prev_bits) last_press = (long)frames;
            prev_bits = now_bits;
            g_wii_trace = 0;
            // one frame of draw-call logging, 8 seconds after the most recent button press
            // one frame of draw-call logging 3 seconds after a button press (at most 4 such frames per run)
            static int traces_done = 0;
            (void)last_press; g_wii_drawtrace = 0; /* set to traces_done < 8 && frames >= 300 && (frames % 150) == 100 to trace */
            if (g_wii_drawtrace) { traces_done++; wlog("[DRAW] trace of frame %lu\n", frames); }
        }
        if (g_wii_trace) wlog("frame %lu begin\n", frames + 1);
        WiiInput_Poll();
        WiiRenderer_BeginFrame();
        const u64 t_res = gettime();
        Resource_RunServer();
        const u64 t_a = gettime();
        Main_StepFrame();
        ADX_ProcessTracks(); // keep the music ring buffer topped up (the PC build does this in its loop too)
        const u64 t_b = gettime();
        Wii_LogGameState(frames);
        WiiRenderer_RenderFrame();
        WiiRenderer_EndFrame();
        step_t += t_b - t_a;
        render_t += gettime() - t_b;
        Main_FinishFrame();
        // Written inside the timed part of the frame, so a slow card write shows up in the frame times.
        const bool log_flushed = (log_thread == LWP_THREAD_NULL) && ((frames + 1) % 3600 == 0);
        if (log_flushed) log_sync_now();

        const u32 frame_ms = (u32)ticks_to_millisecs((gettime() - frame_start));
        if (frame_ms > worst_ms) worst_ms = frame_ms;
        if (frame_ms > 20 && frames > 300) {
            // a missed vsync: log what this frame did (work = frame time minus waiting for vsync)
            wlog("[SLOW] frame %lu: %u ms, work %u us (game %u, card wait %u us [loader reads %u us], unpack %u bytes %u us, gpu wait %u us, tex blocks %u (fallback %u)%s), card bytes %u, conv %u tex %u pal %u us%s\n",
                 frames, frame_ms,
                 (unsigned)ticks_to_microsecs((gettime() - frame_start) - (g_wii_vsync_ticks - s_vs)),
                 (unsigned)ticks_to_microsecs(t_b - t_a), (unsigned)ticks_to_microsecs(t_a - t_res),
                 (unsigned)ticks_to_microsecs(g_wii_afs_ticks - s_afs_t), g_wii_decomp_bytes - s_dec_b,
                 (unsigned)ticks_to_microsecs(g_wii_decomp_ticks - s_dec_t),
                 (unsigned)ticks_to_microsecs(g_wii_gpuwait_ticks - s_gw),
                 g_wii_tex_blocks - s_blk, g_wii_tex_block_fallbacks - s_blkf,
                 g_wii_gpu_timeouts != s_gto ? ", GPU TIMEOUT" : "",
                 g_wii_afs_bytes - s_afs, g_wii_tex_conv - s_tex, g_wii_pal_conv - s_pal,
                 (unsigned)ticks_to_microsecs(g_wii_conv_ticks - s_conv), log_flushed ? ", log written" : "");
        }
        frames++;
        if (frames <= 5) wlog("frame %lu done\n", frames);
        if (frames % 120 == 0) {
            const u32 total_ms = (u32)ticks_to_millisecs((gettime() - window_start));
            wlog("frame %lu: avg %u ms over 120 frames, worst %u ms\n", frames, total_ms / 120, worst_ms);
            {
                extern unsigned g_wii_afs_slow, g_wii_afs_longest_us;
                if (g_wii_afs_slow) {
                    wlog("  card reads over 4 ms: %u (longest %u ms)\n", g_wii_afs_slow, g_wii_afs_longest_us / 1000);
                }
                g_wii_afs_slow = g_wii_afs_longest_us = 0;
            }
            {
                extern unsigned g_wii_tex_conv, g_wii_pal_conv;
                extern unsigned long long g_wii_conv_ticks;
                extern unsigned long long g_wii_gpuwait_ticks, g_wii_vsync_ticks;
                wlog("  prof/frame: game %u us, render+vsync %u us (gpu wait %u, vsync %u), convert %u us (%u tex %u pal per 120)\n",
                     (unsigned)(ticks_to_microsecs(step_t) / 120), (unsigned)(ticks_to_microsecs(render_t) / 120),
                     (unsigned)(ticks_to_microsecs(g_wii_gpuwait_ticks) / 120),
                     (unsigned)(ticks_to_microsecs(g_wii_vsync_ticks) / 120),
                     (unsigned)(ticks_to_microsecs(g_wii_conv_ticks) / 120), g_wii_tex_conv, g_wii_pal_conv);
                g_wii_gpuwait_ticks = g_wii_vsync_ticks = 0;
                step_t = render_t = 0;
                g_wii_conv_ticks = 0;
                g_wii_tex_conv = g_wii_pal_conv = 0;
            }
            window_start = gettime();
            worst_ms = 0;
        }
    }

    log_stop_thread();
    wii_log_sync = 1;
    wlog("exiting after %lu frames\n", frames);
    Main_Finish();
    if (home_exit) Wii_ReturnToLauncher();
    return 0;
}

#endif // CRS_APP_DRIVER_WII
