// Wii GX renderer. Written from the PSP renderer and the SDL GPU
// renderer (the reference for texture/palette formats). Needs devkitPPC + libogc.
//
// Design:
//  * Game textures/palettes stay in the game's PS2-style formats (FLTexture). On first use (or after
//    Create/Unlock marks them dirty) they are converted ONCE into GX tiled formats and cached:
//      PSMT8  -> GX_TF_CI8   (8x4 tiles)      PSMT4  -> GX_TF_CI4  (8x8 tiles)
//      PSMCT16-> GX_TF_RGB5A3 (4x4 tiles)     PSMCT32-> GX_TF_RGBA8 (4x4 tiles, AR/GB planes)
//    Palettes become 16-bit RGB5A3 TLUTs.
//  * Output is the 384x224 game image stretched to the full screen (4:3), like the arcade.
//  * Depth: game Z (0..65535, bigger = nearer) is mapped to an ortho depth with LEQUAL.
#if CRS_VIDEO_DRIVER_WII

#include "platform/video/wii/wii_renderer.h"

#include "common.h"
#include "port/utils.h"
#include "sf33rd/AcrSDK/common/plcommon.h"
#include "sf33rd/AcrSDK/ps2/flps2etc.h"
#include "sf33rd/AcrSDK/ps2/flps2render.h"
#include "sf33rd/AcrSDK/ps2/foundaps2.h"

#include <SDL3/SDL.h>
#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <libgraph.h>

#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GAME_WIDTH 384
#define GAME_HEIGHT 224
#define FIFO_SIZE (256 * 1024)
#define Z_RANGE 65536.0f
#define WII_TRACE 0 // bring-up tracing off (set to 1 to log texture/palette conversions)

typedef struct WiiTex {
    void* data;        // GX-tiled pixels (32-byte aligned)
    const void* src;   // source pointer used for the last conversion
    int w, h;
    int fmt;           // PS2 format
    GXTexObj obj;
    bool valid;
    bool dirty;
    unsigned used_frame; // g_frame value when last handed to GX
} WiiTex;

typedef struct WiiPal {
    uint16_t* data;    // 256 RGB5A3 entries, 32-byte aligned
    uint16_t* spare;   // second buffer, swapped in when 'data' is still queued on the GPU
    unsigned spare_frame; // last frame 'spare' was handed to GX
    const void* src;
    int count;
    GXTlutObj tlut4;
    GXTlutObj tlut8;
    bool valid;
    bool dirty;
    unsigned used_frame;
} WiiPal;

static GXRModeObj* rmode = NULL;
static void* xfb[3] = { NULL, NULL, NULL };
static int fb = 0;
static bool initialized = false;
static float screen_w = 640.0f;
static float screen_h = 480.0f;

static WiiTex textures[FL_TEXTURE_MAX];
static WiiPal palettes[FL_PALETTE_MAX];

static int bound_tex = -1;
static int bound_pal = -1;
static unsigned int current_texture_code = 0;
static bool textured_state = false;
static bool state_known = false;

// ---------------------------------------------------------------- helpers

int g_wii_drawtrace = 0; // set for one frame by wii_app.c: logs every draw call
static int drawtrace_lines = 0;
#define DTRACE(...) do { if (g_wii_drawtrace && drawtrace_lines < 1200) { drawtrace_lines++; SDL_Log(__VA_ARGS__); } } while (0)

static const void* get_source_pixels(const FLTexture* texture) {
    if (texture->wkVram != NULL) {
        return texture->wkVram;
    }
    if (texture->mem_handle != 0) {
        return flPS2GetSystemBuffAdrs(texture->mem_handle);
    }
    return NULL;
}

static float snap(float v) {
    return (float)((int)v);
}

static float to_screen_x(float x) {
    return snap(x * (screen_w / (float)GAME_WIDTH));
}

static float to_screen_y(float y) {
    return snap(y * (screen_h / (float)GAME_HEIGHT));
}

// Game Z (bigger = nearer) -> view-space z for a (0 .. Z_RANGE) ortho volume.
static float to_view_z(float game_z) {
    float z = game_z;
    if (z < 0.0f) z = 0.0f;
    if (z > Z_RANGE - 1.0f) z = Z_RANGE - 1.0f;
    return z - Z_RANGE; // -(Z_RANGE - z): nearer sprites get smaller distance
}

// 16-bit PS2 pixel (A1 B5 G5 R5) -> GX RGB5A3 (big-endian u16, native on Wii).
static uint16_t ct16_to_rgb5a3(uint16_t p) {
    const unsigned r = p & 0x1F;
    const unsigned g = (p >> 5) & 0x1F;
    const unsigned b = (p >> 10) & 0x1F;
    if (p & 0x8000) {
        return (uint16_t)(0x8000 | (r << 10) | (g << 5) | b);
    }
    // Transparent: alpha 0, colors reduced to 4 bits.
    return (uint16_t)(((r >> 1) << 8) | ((g >> 1) << 4) | (b >> 1));
}

// 32-bit PS2 pixel bytes R,G,B,A -> RGB5A3.
static uint16_t rgba8_to_rgb5a3(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a >= 0xE0) {
        return (uint16_t)(0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
    }
    return (uint16_t)(((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
}

// The game stores 16/32-bit pixels and palette entries as native values (flps2vram.c), so read them natively.
static uint16_t le16(const uint8_t* p) {
    uint16_t v;
    memcpy(&v, p, 2);
    return v;
}

// PSMCT32 pixel value: R in the low byte, then G, B, A (as a native u32).
static void ct32(const uint8_t* p, uint8_t* r, uint8_t* g, uint8_t* b, uint8_t* a) {
    uint32_t v;
    memcpy(&v, p, 4);
    *r = (uint8_t)v; *g = (uint8_t)(v >> 8); *b = (uint8_t)(v >> 16); *a = (uint8_t)(v >> 24);
}

static int round_up(int v, int m) {
    return (v + m - 1) / m * m;
}

// GX runs asynchronously and the CPU is allowed to build the next frame while the GPU still draws the last one. A
// buffer that was handed to GX in a frame the GPU has not finished must not be overwritten or freed yet. Each frame ends
// with a draw-sync token; frames_done() says how many frames the GPU has completed.
static unsigned g_frame = 1;   // the frame being built
static unsigned g_issued = 0;  // last frame whose end-of-frame token was queued
static unsigned frames_done(void) {
    unsigned done = (g_issued & ~0xFFFFu) | (unsigned)GX_GetDrawSync();
    if (done > g_issued) {
        done -= 0x10000u;
    }
    return done;
}
static bool in_flight(unsigned used_frame) {
    return used_frame != 0 && used_frame > frames_done();
}

typedef struct Garbage {
    void* p;
    unsigned frame;
} Garbage;
static Garbage g_garbage[1024];
static int g_garbage_n;
static void defer_free(void* p) {
    if (p == NULL) {
        return;
    }
    if (g_garbage_n < (int)(sizeof(g_garbage) / sizeof(g_garbage[0]))) {
        g_garbage[g_garbage_n].p = p;
        g_garbage[g_garbage_n].frame = g_frame;
        g_garbage_n++;
    } else {
        GX_DrawDone();
        free(p);
    }
}
static void collect_garbage(void) {
    const unsigned done = frames_done();
    int keep = 0;
    for (int i = 0; i < g_garbage_n; i++) {
        if (g_garbage[i].frame <= done) {
            free(g_garbage[i].p);
        } else {
            g_garbage[keep++] = g_garbage[i];
        }
    }
    g_garbage_n = keep;
}

static void convert_texture_impl(WiiTex* t, const FLTexture* fl, const uint8_t* src) {
    const int w = fl->width;
    const int h = fl->height;
    int tw, th, bytes_per_tile;
    switch (fl->format) {
    case SCE_GS_PSMT8:    tw = 8; th = 4; bytes_per_tile = 32; break;
    case SCE_GS_PSMT4:    tw = 8; th = 8; bytes_per_tile = 32; break;
    case SCE_GS_PSMCT16:  tw = 4; th = 4; bytes_per_tile = 32; break;
    case SCE_GS_PSMCT24:
    case SCE_GS_PSMCT32:  tw = 4; th = 4; bytes_per_tile = 64; break;
    default:
        fatal_error("Unhandled Wii texture format: %d", fl->format);
        return;
    }

#if WII_TRACE
    SDL_Log("[GX] texture convert handle %d %dx%d fmt=%d src=%p", (int)(t - textures) + 1, w, h, fl->format, (const void*)src);
#endif
    const int pw = round_up(w, tw);
    const int ph = round_up(h, th);
    const int tiles_x = pw / tw;
    const size_t size = (size_t)tiles_x * (ph / th) * bytes_per_tile;

    if (t->data != NULL) {
        if (in_flight(t->used_frame)) {
            defer_free(t->data); // earlier draws this frame may still read the old texels
        } else {
            free(t->data);
        }
    }
    t->data = memalign(32, size);
    if (t->data == NULL) {
        fatal_error("Out of memory for Wii texture (%d x %d)", w, h);
    }
    uint8_t* dst = (uint8_t*)t->data;

    if (fl->format == SCE_GS_PSMT8 && (w & 7) == 0 && (h & 3) == 0) {
        // Fast path: GX CI8 tiles are 8x4 pixels, so each tile row is an 8-byte copy. Reading the source from MEM2 is
        // latency bound, so the next band of 4 rows is prefetched while this one is copied, and the destination lines are
        // zeroed in the cache instead of being fetched first.
        DCZeroRange(dst, (u32)size);
        for (int l = 0; l < 4 * w; l += 32) __builtin_prefetch(src + l);
        for (int by = 0; by < h / 4; by++) {
            if (by + 1 < h / 4) {
                const uint8_t* nx = src + (size_t)(by + 1) * 4 * w;
                for (int l = 0; l < 4 * w; l += 32) __builtin_prefetch(nx + l);
            }
            const uint8_t* s0 = src + (size_t)by * 4 * w;
            uint8_t* d0 = dst + (size_t)by * tiles_x * 32;
            for (int bx = 0; bx < tiles_x; bx++) {
                const uint8_t* sp = s0 + bx * 8;
                uint8_t* dp = d0 + bx * 32;
                memcpy(dp, sp, 8);
                memcpy(dp + 8, sp + w, 8);
                memcpy(dp + 16, sp + 2 * (size_t)w, 8);
                memcpy(dp + 24, sp + 3 * (size_t)w, 8);
            }
        }
    } else if (fl->format == SCE_GS_PSMT4 && (w & 7) == 0 && (h & 7) == 0) {
        // Fast path: GX CI4 tiles are 8x8 pixels (4 bytes per row); the nibble order is the opposite of the PS2's.
        const size_t row_bytes = (size_t)w / 2;
        DCZeroRange(dst, (u32)size);
        for (size_t l = 0; l < 8 * row_bytes; l += 32) __builtin_prefetch(src + l);
        for (int by = 0; by < h / 8; by++) {
            if (by + 1 < h / 8) {
                const uint8_t* nx = src + (size_t)(by + 1) * 8 * row_bytes;
                for (size_t l = 0; l < 8 * row_bytes; l += 32) __builtin_prefetch(nx + l);
            }
            const uint8_t* s0 = src + (size_t)by * 8 * row_bytes;
            uint8_t* d0 = dst + (size_t)by * tiles_x * 32;
            for (int bx = 0; bx < tiles_x; bx++) {
                const uint8_t* sp = s0 + bx * 4;
                uint8_t* dp = d0 + bx * 32;
                for (int r = 0; r < 8; r++) {
                    uint32_t v;
                    memcpy(&v, sp + (size_t)r * row_bytes, 4);
                    v = ((v & 0x0F0F0F0Fu) << 4) | ((v >> 4) & 0x0F0F0F0Fu);
                    memcpy(dp + r * 4, &v, 4);
                }
            }
        }
    } else {
    memset(dst, 0, size);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t tile = (size_t)(y / th) * tiles_x + (x / tw);
            const int tx = x % tw;
            const int ty = y % th;
            uint8_t* tile_dst = dst + tile * bytes_per_tile;

            switch (fl->format) {
            case SCE_GS_PSMT8:
                tile_dst[ty * 8 + tx] = src[(size_t)y * w + x];
                break;

            case SCE_GS_PSMT4: {
                // Source: two pixels per byte, even x in the LOW nibble (see palette4 shader).
                const uint8_t packed = src[((size_t)y * w + x) / 2];
                const uint8_t idx = (x & 1) ? (packed >> 4) : (packed & 0x0F);
                uint8_t* d = &tile_dst[ty * 4 + tx / 2];
                // GX CI4: left pixel in the HIGH nibble.
                if (tx & 1) {
                    *d = (uint8_t)((*d & 0xF0) | idx);
                } else {
                    *d = (uint8_t)((*d & 0x0F) | (idx << 4));
                }
                break;
            }

            case SCE_GS_PSMCT16: {
                const uint16_t v = ct16_to_rgb5a3(le16(src + ((size_t)y * w + x) * 2));
                uint16_t* d = (uint16_t*)tile_dst + (ty * 4 + tx);
                *d = v;
                break;
            }

            case SCE_GS_PSMCT24:
            case SCE_GS_PSMCT32: {
                const uint8_t* p = src + ((size_t)y * w + x) * 4;
                uint8_t cr, cg, cb, ca;
                ct32(p, &cr, &cg, &cb, &ca);
                const int i = ty * 4 + tx;
                tile_dst[i * 2 + 0] = ca;         // A
                tile_dst[i * 2 + 1] = cr;         // R
                tile_dst[32 + i * 2 + 0] = cg;    // G
                tile_dst[32 + i * 2 + 1] = cb;    // B
                break;
            }
            }
        }
    }
    }

    DCFlushRange(t->data, size);

    u8 gx_fmt;
    switch (fl->format) {
    case SCE_GS_PSMT8:   gx_fmt = GX_TF_CI8; break;
    case SCE_GS_PSMT4:   gx_fmt = GX_TF_CI4; break;
    case SCE_GS_PSMCT16: gx_fmt = GX_TF_RGB5A3; break;
    default:             gx_fmt = GX_TF_RGBA8; break;
    }

    const u8 tlut_name = (fl->format == SCE_GS_PSMT8) ? GX_BIGTLUT0 : GX_TLUT0;
    if (gx_fmt == GX_TF_CI8 || gx_fmt == GX_TF_CI4) {
        GX_InitTexObjCI(&t->obj, t->data, (u16)w, (u16)h, gx_fmt, GX_CLAMP, GX_CLAMP, GX_FALSE, tlut_name);
    } else {
        GX_InitTexObj(&t->obj, t->data, (u16)w, (u16)h, gx_fmt, GX_CLAMP, GX_CLAMP, GX_FALSE);
    }
    GX_InitTexObjFilterMode(&t->obj, GX_NEAR, GX_NEAR);

    t->w = w;
    t->h = h;
    t->fmt = fl->format;
    t->src = src;
    t->valid = true;
    t->dirty = false;
    GX_InvalidateTexAll();
}

static void convert_palette_impl(WiiPal* p, const FLTexture* fl, const uint8_t* src) {
    const int num = fl->width * fl->height;
    const int count = num > 256 ? 256 : num;
#if WII_TRACE
    SDL_Log("[GX] palette convert handle %d %d colors fmt=%d src=%p", (int)(p - palettes) + 1, num, fl->format, (const void*)src);
#endif

    if (p->data == NULL) {
        p->data = memalign(32, 256 * sizeof(uint16_t));
        p->spare = memalign(32, 256 * sizeof(uint16_t));
        if (p->data == NULL || p->spare == NULL) {
            fatal_error("Out of memory for Wii palette");
        }
        p->spare_frame = 0;
    } else if (in_flight(p->used_frame)) {
        // A GX_LoadTlut queued this frame may not have read the old colors yet: write the other buffer.
        if (in_flight(p->spare_frame)) {
            GX_DrawDone(); // rare: both buffers still queued
        }
        uint16_t* t = p->data;
        p->data = p->spare;
        p->spare = t;
        p->spare_frame = p->used_frame;
    }
    memset(p->data, 0, 256 * sizeof(uint16_t));

    for (int i = 0; i < count; i++) {
        if (fl->format == SCE_GS_PSMCT16) {
            p->data[i] = ct16_to_rgb5a3(le16(src + i * 2));
        } else if (fl->format == SCE_GS_PSMCT32 || fl->format == SCE_GS_PSMCT24) {
            uint8_t cr, cg, cb, ca;
            ct32(src + i * 4, &cr, &cg, &cb, &ca);
            p->data[i] = rgba8_to_rgb5a3(cr, cg, cb, ca);
        } else {
            fatal_error("Unhandled Wii palette format: %d", fl->format);
        }
    }

    DCFlushRange(p->data, 256 * sizeof(uint16_t));
    GX_InitTlutObj(&p->tlut4, p->data, GX_TL_RGB5A3, 16);
    GX_InitTlutObj(&p->tlut8, p->data, GX_TL_RGB5A3, 256);

    p->count = count;
    p->src = src;
    p->valid = true;
    p->dirty = false;
    GX_InvalidateTexAll();
}

// ---------------------------------------------------------------- GX state

static void set_textured(bool textured) {
    if (state_known && textured == textured_state) {
        return;
    }

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);

    if (textured) {
        GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
        GX_SetNumTexGens(1);
        GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    } else {
        GX_SetNumTexGens(0);
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
    }

    textured_state = textured;
    state_known = true;
}

static inline void emit_vertex(float x, float y, float z, uint32_t argb) {
    GX_Position3f32(x, y, z);
    GX_Color4u8((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF, (argb >> 24) & 0xFF);
}

static inline void emit_tex_vertex(float x, float y, float z, float s, float t, uint32_t argb) {
    emit_vertex(x, y, z, argb);
    GX_TexCoord2f32(s, t);
}

static void draw_sprite_rect(
    float x0, float y0, float z, float s0, float t0, float x1, float y1, float s1, float t1, uint32_t color
) {
    set_textured(true);
    const float sx0 = to_screen_x(x0), sy0 = to_screen_y(y0);
    const float sx1 = to_screen_x(x1), sy1 = to_screen_y(y1);
    const float vz = to_view_z(z);

    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    emit_tex_vertex(sx0, sy0, vz, s0, t0, color);
    emit_tex_vertex(sx1, sy0, vz, s1, t0, color);
    emit_tex_vertex(sx1, sy1, vz, s1, t1, color);
    emit_tex_vertex(sx0, sy1, vz, s0, t1, color);
    GX_End();
}

// Profiling counters (read and reset by the app loop once per 120 frames).
unsigned g_wii_tex_conv, g_wii_pal_conv;
unsigned long long g_wii_conv_ticks;
unsigned long long g_wii_gpuwait_ticks, g_wii_vsync_ticks;
unsigned g_wii_gpu_timeouts;
static void convert_texture(WiiTex* t, const FLTexture* fl, const uint8_t* src) {
    const unsigned long long t0 = gettime();
    convert_texture_impl(t, fl, src);
    g_wii_conv_ticks += gettime() - t0;
    g_wii_tex_conv++;
}
static void convert_palette(WiiPal* p, const FLTexture* fl, const uint8_t* src) {
    const unsigned long long t0 = gettime();
    convert_palette_impl(p, fl, src);
    g_wii_conv_ticks += gettime() - t0;
    g_wii_pal_conv++;
}

// ---------------------------------------------------------------- public API

void WiiRenderer_Init() {
    if (initialized) {
        return;
    }

    // 240p progressive (non-interlaced) output, with the vertical blur filter off: the game is a 224-line 2D game.
    {
        static GXRModeObj mode240;
        GXRModeObj* base;
        switch (VIDEO_GetCurrentTvMode()) {
        case VI_PAL:
            base = &TVEurgb60Hz240Ds;
            break;
        case VI_MPAL:
            base = &TVMpal240Ds;
            break;
        case VI_EURGB60:
            base = &TVEurgb60Hz240Ds;
            break;
        default:
            base = &TVNtsc240Ds;
            break;
        }
        mode240 = *base;
        mode240.aa = GX_FALSE;
        mode240.vfilter[0] = 0;
        mode240.vfilter[1] = 0;
        mode240.vfilter[2] = 0;
        mode240.vfilter[3] = 64;
        mode240.vfilter[4] = 0;
        mode240.vfilter[5] = 0;
        mode240.vfilter[6] = 0;
        // Render at the game's own 384x224 so every game pixel is exactly one framebuffer pixel. The video interface
        // stretches the 384-pixel lines to full screen width in hardware, as the arcade board's output does on a CRT.
        // 224 of the 240 lines are used, centered.
        mode240.fbWidth = GAME_WIDTH;
        mode240.efbHeight = GAME_HEIGHT;
        mode240.xfbHeight = GAME_HEIGHT;
        // In the 240-line (double-strike) modes viYOrigin counts 240-line rows, viHeight counts 480-line rows.
        mode240.viYOrigin = (u16)(mode240.viYOrigin + (mode240.viHeight - 2 * GAME_HEIGHT) / 4);
        mode240.viHeight = 2 * GAME_HEIGHT;
        rmode = &mode240;
    }
    screen_w = (float)rmode->fbWidth;
    screen_h = (float)rmode->efbHeight;

    xfb[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    xfb[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    xfb[2] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    for (int i = 0; i < 3; i++) {
        VIDEO_ClearFrameBuffer(rmode, xfb[i], COLOR_BLACK);
    }
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) {
        VIDEO_WaitVSync();
    }

    void* fifo = memalign(32, FIFO_SIZE);
    memset(fifo, 0, FIFO_SIZE);
    GX_Init(fifo, FIFO_SIZE);

    GX_SetCopyClear((GXColor){ 0, 0, 0, 255 }, GX_MAX_Z24);
    GX_SetViewport(0, 0, rmode->fbWidth, rmode->efbHeight, 0, 1);
    GX_SetScissor(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyYScale((f32)rmode->xfbHeight / (f32)rmode->efbHeight);
    GX_SetDispCopySrc(0, 0, rmode->fbWidth, rmode->efbHeight);
    GX_SetDispCopyDst(rmode->fbWidth, rmode->xfbHeight);
    GX_SetCopyFilter(rmode->aa, rmode->sample_pattern, GX_FALSE, rmode->vfilter);
    GX_SetFieldMode(rmode->field_rendering, ((rmode->viHeight == 2 * rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE));
    GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_NONE);
    GX_SetDispCopyGamma(GX_GM_1_0);

    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_VTX, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTevStages(1);

    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);

    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
    GX_SetAlphaCompare(GX_GREATER, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetZCompLoc(GX_FALSE); // test depth after texturing so alpha-rejected texels don't write Z
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    GX_SetColorUpdate(GX_TRUE);
    GX_SetAlphaUpdate(GX_FALSE);

    // Ortho volume: x 0..W, y 0..H, view distance 0..Z_RANGE.
    Mtx44 proj;
    guOrtho(proj, 0.0f, screen_h, 0.0f, screen_w, 0.0f, Z_RANGE);
    GX_LoadProjectionMtx(proj, GX_ORTHOGRAPHIC);

    Mtx modelview;
    guMtxIdentity(modelview);
    GX_LoadPosMtxImm(modelview, GX_PNMTX0);

    memset(textures, 0, sizeof(textures));
    memset(palettes, 0, sizeof(palettes));
    state_known = false;
    set_textured(true);

    initialized = true;
    fb = 0;
}

void WiiRenderer_Shutdown() {
    if (!initialized) {
        return;
    }

    for (int i = 0; i < FL_TEXTURE_MAX; i++) {
        free(textures[i].data);
    }
    for (int i = 0; i < FL_PALETTE_MAX; i++) {
        free(palettes[i].data);
        free(palettes[i].spare);
    }
    memset(textures, 0, sizeof(textures));
    memset(palettes, 0, sizeof(palettes));
    GX_Flush();
    VIDEO_SetBlack(true);
    VIDEO_Flush();
    initialized = false;
}

void WiiRenderer_BeginFrame() {
    bound_tex = -1;
    bound_pal = -1;
    current_texture_code = 0;

    // Fill the frame with the game's clear color at the far plane.
    const uint32_t clear = flPs2State.FrameClearColor;
    set_textured(false);
    GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE);
    GX_Begin(GX_QUADS, GX_VTXFMT0, 4);
    emit_vertex(0.0f, 0.0f, -Z_RANGE, clear | 0xFF000000u);
    emit_vertex(screen_w, 0.0f, -Z_RANGE, clear | 0xFF000000u);
    emit_vertex(screen_w, screen_h, -Z_RANGE, clear | 0xFF000000u);
    emit_vertex(0.0f, screen_h, -Z_RANGE, clear | 0xFF000000u);
    GX_End();
    GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
}

void WiiRenderer_RenderFrame() {
    // Do nothing
}

void WiiRenderer_EndFrame() {
    // Queue this frame's copy into its framebuffer and a draw-sync token, but do not wait for the GPU: the CPU goes on
    // to build the next frame while the GPU draws this one. Three framebuffers keep the copy away from the picture
    // being scanned out. The picture shown is the previous frame's.
    const int cur = (int)(g_frame % 3);
    const int prev = (int)((g_frame + 2) % 3);
    GX_SetCopyClear((GXColor){ 0, 0, 0, 255 }, GX_MAX_Z24);
    GX_CopyDisp(xfb[cur], GX_TRUE);
    GX_SetDrawSync((u16)g_frame);
    GX_Flush();
    g_issued = g_frame;
    g_frame++;

    // The previous frame must be finished before it is shown.
    const u64 t_wait = gettime();
    while (frames_done() + 1 < g_issued) {
        if (ticks_to_millisecs(gettime() - t_wait) >= 20) {
            // The previous frame's marker never showed up: wait for the GPU to finish everything instead.
            GX_DrawDone();
            g_wii_gpu_timeouts++;
            break;
        }
    }
    collect_garbage();
    const u64 t_vs = gettime();
    g_wii_gpuwait_ticks += t_vs - t_wait;

    VIDEO_SetNextFramebuffer(xfb[prev]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    g_wii_vsync_ticks += gettime() - t_vs;
}

void WiiRenderer_CreateTexture(unsigned int th) {
    const unsigned int handle = LO_16_BITS(th);
    if (handle == 0 || handle > FL_TEXTURE_MAX) {
        fatal_error("Invalid Wii texture handle: %u", handle);
    }
    textures[handle - 1].dirty = true;
    if (bound_tex == (int)handle - 1) bound_tex = -1;
}

unsigned g_wii_tex_blocks, g_wii_tex_block_fallbacks;

// The game rewrote some 16x16 blocks of this texture's source (sprite cells): re-tile only those blocks in place.
void WiiRenderer_UpdateTextureBlocks(unsigned int th, const unsigned short* blocks, int rows) {
    if (th == 0 || th > FL_TEXTURE_MAX) {
        return;
    }
    WiiTex* t = &textures[th - 1];
    const FLTexture* fl = &flTexture[th - 1];
    const uint8_t* src = (const uint8_t*)get_source_pixels(fl);
    if (src == NULL || !t->valid || t->dirty || t->src != src || t->data == NULL || t->w != fl->width ||
        t->h != fl->height || t->fmt != fl->format || (fl->width & 15) || (fl->height & 15) ||
        (fl->format != SCE_GS_PSMT8 && fl->format != SCE_GS_PSMCT16) || in_flight(t->used_frame)) {
        // not converted yet, or the GPU may still read it: convert the whole texture into a fresh buffer on next use
        t->dirty = true;
        if (bound_tex == (int)th - 1) bound_tex = -1;
        g_wii_tex_block_fallbacks++;
        return;
    }
    const unsigned long long t0 = gettime();
    const int w = fl->width;
    uint8_t* dst = (uint8_t*)t->data;
    for (int by = 0; by < rows; by++) {
        const unsigned bits = blocks[by];
        if (bits == 0) continue;
        for (int bx = 0; bx < 16 && bx * 16 < w; bx++) {
            if (!(bits & (1u << bx))) continue;
            g_wii_tex_blocks++;
            if (fl->format == SCE_GS_PSMT8) {
                // CI8 tiles are 8x4 (32 bytes): a 16x16 block is 2 tiles wide, 4 tiles tall
                const int tiles_x = w / 8;
                for (int ty = by * 4; ty < by * 4 + 4; ty++) {
                    uint8_t* d = dst + ((size_t)ty * tiles_x + bx * 2) * 32;
                    for (int k = 0; k < 2; k++) {
                        const uint8_t* sp = src + (size_t)ty * 4 * w + (bx * 2 + k) * 8;
                        memcpy(d + k * 32, sp, 8);
                        memcpy(d + k * 32 + 8, sp + w, 8);
                        memcpy(d + k * 32 + 16, sp + 2 * (size_t)w, 8);
                        memcpy(d + k * 32 + 24, sp + 3 * (size_t)w, 8);
                    }
                    DCFlushRange(d, 64);
                }
            } else {
                // RGB5A3 tiles are 4x4 (32 bytes): a 16x16 block is 4 tiles wide, 4 tiles tall
                const int tiles_x = w / 4;
                for (int ty = by * 4; ty < by * 4 + 4; ty++) {
                    uint16_t* d = (uint16_t*)(dst + ((size_t)ty * tiles_x + bx * 4) * 32);
                    for (int k = 0; k < 4; k++) {
                        for (int r = 0; r < 4; r++) {
                            const uint8_t* sp = src + (((size_t)ty * 4 + r) * w + (bx * 4 + k) * 4) * 2;
                            for (int c = 0; c < 4; c++) {
                                d[k * 16 + r * 4 + c] = ct16_to_rgb5a3(le16(sp + c * 2));
                            }
                        }
                    }
                    DCFlushRange(d, 128);
                }
            }
        }
    }
    GX_InvalidateTexAll();
    g_wii_conv_ticks += gettime() - t0;
}

void WiiRenderer_DestroyTexture(unsigned int texture_handle) {
    if (texture_handle == 0 || texture_handle > FL_TEXTURE_MAX) {
        return;
    }
    WiiTex* t = &textures[texture_handle - 1];
    if (in_flight(t->used_frame)) defer_free(t->data); else free(t->data);
    memset(t, 0, sizeof(*t));
    if (bound_tex == (int)texture_handle - 1) bound_tex = -1;
}

void WiiRenderer_UnlockTexture(unsigned int th) {
    WiiRenderer_CreateTexture(th);
}

void WiiRenderer_CreatePalette(unsigned int ph) {
    const unsigned int handle = HI_16_BITS(ph);
    if (handle == 0 || handle > FL_PALETTE_MAX) {
        return;
    }
    palettes[handle - 1].dirty = true;
    if (bound_pal == (int)handle - 1) bound_pal = -1;
}

void WiiRenderer_DestroyPalette(unsigned int palette_handle) {
    if (palette_handle == 0 || palette_handle > FL_PALETTE_MAX) {
        return;
    }
    WiiPal* p = &palettes[palette_handle - 1];
    if (in_flight(p->used_frame)) { defer_free(p->data); defer_free(p->spare); } else { free(p->data); free(p->spare); }
    memset(p, 0, sizeof(*p));
    if (bound_pal == (int)palette_handle - 1) bound_pal = -1;
}

void WiiRenderer_UnlockPalette(unsigned int ph) {
    WiiRenderer_CreatePalette(ph << 16);
}

void WiiRenderer_SetTexture(unsigned int th) {
    const int ti = (int)LO_16_BITS(th) - 1;
    const int pi = (int)HI_16_BITS(th) - 1;

    if (ti < 0 || ti >= FL_TEXTURE_MAX) {
        fatal_error("Invalid Wii texture handle: %d", ti + 1);
    }

    const FLTexture* fl_tex = &flTexture[ti];
    WiiTex* tex = &textures[ti];
    const void* tex_src = get_source_pixels(fl_tex);

    if (tex_src == NULL) {
        return;
    }

    if (!tex->valid || tex->dirty || tex->src != tex_src) {
        convert_texture(tex, fl_tex, (const uint8_t*)tex_src);
        bound_tex = -1;
    }

    const bool indexed = (fl_tex->format == SCE_GS_PSMT8) || (fl_tex->format == SCE_GS_PSMT4);

    if (indexed && pi >= 0 && pi < FL_PALETTE_MAX) {
        const FLTexture* fl_pal = &flPalette[pi];
        WiiPal* pal = &palettes[pi];
        const void* pal_src = get_source_pixels(fl_pal);

        if (pal_src != NULL && (!pal->valid || pal->dirty || pal->src != pal_src)) {
            convert_palette(pal, fl_pal, (const uint8_t*)pal_src);
            bound_pal = -1;
        }

        if (pal->valid && (bound_pal != pi || bound_tex != ti)) {
            if (fl_tex->format == SCE_GS_PSMT8) {
                GX_LoadTlut(&pal->tlut8, GX_BIGTLUT0);
            } else {
                GX_LoadTlut(&pal->tlut4, GX_TLUT0);
            }
            bound_pal = pi;
            pal->used_frame = g_frame;
        }
    }

    if (bound_tex != ti) {
        GX_LoadTexObj(&tex->obj, GX_TEXMAP0);
        bound_tex = ti;
    }

    tex->used_frame = g_frame;
    current_texture_code = th;
    DTRACE("[DRAW] tex %d pal %d fmt %d %dx%d", ti + 1, pi + 1, fl_tex->format, fl_tex->width, fl_tex->height);
}

void WiiRenderer_DrawTexturedQuad(const Sprite* sprite, unsigned int color) {
    DTRACE("[DRAW] quad (%.0f,%.0f) (%.0f,%.0f) uv (%.3f,%.3f) (%.3f,%.3f)", sprite->v[0].x, sprite->v[0].y,
           sprite->v[3].x, sprite->v[3].y, sprite->t[0].s, sprite->t[0].t, sprite->t[3].s, sprite->t[3].t);
    set_textured(true);

    GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);
    for (int i = 0; i < 4; i++) {
        emit_tex_vertex(
            to_screen_x(sprite->v[i].x),
            to_screen_y(sprite->v[i].y),
            to_view_z(flPS2ConvScreenFZ(sprite->v[i].z)),
            sprite->t[i].s,
            sprite->t[i].t,
            color
        );
    }
    GX_End();
}

void WiiRenderer_DrawSprite(const Sprite* sprite, unsigned int color) {
    DTRACE("[DRAW] sprite (%.0f,%.0f)-(%.0f,%.0f) uv (%.3f,%.3f)-(%.3f,%.3f)", sprite->v[0].x, sprite->v[0].y,
           sprite->v[3].x, sprite->v[3].y, sprite->t[0].s, sprite->t[0].t, sprite->t[3].s, sprite->t[3].t);
    draw_sprite_rect(
        sprite->v[0].x,
        sprite->v[0].y,
        flPS2ConvScreenFZ(sprite->v[0].z),
        sprite->t[0].s,
        sprite->t[0].t,
        sprite->v[3].x,
        sprite->v[3].y,
        sprite->t[3].s,
        sprite->t[3].t,
        color
    );
}

void WiiRenderer_DrawSprite2(const Sprite2* sprite2) {
    DTRACE("[DRAW] sprite2 (%.0f,%.0f)-(%.0f,%.0f) uv (%.3f,%.3f)-(%.3f,%.3f) code %08x", sprite2->v[0].x,
           sprite2->v[0].y, sprite2->v[1].x, sprite2->v[1].y, sprite2->t[0].s, sprite2->t[0].t, sprite2->t[1].s,
           sprite2->t[1].t, sprite2->tex_code);
    draw_sprite_rect(
        sprite2->v[0].x,
        sprite2->v[0].y,
        flPS2ConvScreenFZ(sprite2->v[0].z),
        sprite2->t[0].s,
        sprite2->t[0].t,
        sprite2->v[1].x,
        sprite2->v[1].y,
        sprite2->t[1].s,
        sprite2->t[1].t,
        sprite2->vertex_color
    );
}

void WiiRenderer_DrawSolidQuad(const Quad* quad, unsigned int color) {
    set_textured(false);

    GX_Begin(GX_TRIANGLESTRIP, GX_VTXFMT0, 4);
    for (int i = 0; i < 4; i++) {
        emit_vertex(
            to_screen_x(quad->v[i].x),
            to_screen_y(quad->v[i].y),
            to_view_z(flPS2ConvScreenFZ(quad->v[i].z)),
            color
        );
    }
    GX_End();
}

#endif // CRS_VIDEO_DRIVER_WII
