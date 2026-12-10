// SPDX-License-Identifier: GPL-3.0-only
// Starts another DOL from the SD card (shared by the launcher and the games, which return to the launcher this way).
#pragma once
#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/audio.h>
#include <ogc/cache.h>
#include <wiiuse/wpad.h>
#include <cstdio>
#include <cstring>

struct Seg { u32 src, dst, len; };
struct Job { u32 n; Seg seg[18]; u32 bss, bssLen, entry; };

// Runs from MEM2 (copied there), so that the program it loads can take over all of MEM1. Leaf code, no calls, nothing
// that needs its own address: it is copied byte for byte.
extern "C" __attribute__((noinline, noreturn, optimize("no-tree-loop-distribute-patterns", "O1"))) void BootStub(Job *j) {
    for (u32 s = 0; s < j->n; s++) {
        volatile u32 *d = (volatile u32 *)j->seg[s].dst;
        const volatile u32 *p = (const volatile u32 *)j->seg[s].src;
        const u32 words = (j->seg[s].len + 3) / 4;
        for (u32 i = 0; i < words; i++) d[i] = p[i];
        for (u32 a = j->seg[s].dst & ~31u; a < j->seg[s].dst + j->seg[s].len; a += 32) asm volatile("dcbst 0,%0 ; sync ; icbi 0,%0" ::"r"(a));
    }
    volatile u32 *b = (volatile u32 *)j->bss;
    for (u32 i = 0; i < j->bssLen / 4; i++) b[i] = 0;
    for (u32 a = j->bss & ~31u; a < j->bss + j->bssLen; a += 32) asm volatile("dcbst 0,%0 ; sync ; icbi 0,%0" ::"r"(a));
    asm volatile("sync ; isync");
    ((void (*)())j->entry)();
    for (;;) {
    }
}

// alloc: where the image goes. It must not be in the memory the new program loads into (MEM1 below 0x81800000 or so).
static const char *BootDol(const char *path, void *(*alloc)(u32 size)) {
    FILE *f = fopen(path, "rb");
    if (!f) return "program not found";
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0x100 || size > 40 * 1024 * 1024) {
        fclose(f);
        return "bad program file";
    }
    u8 *img = (u8 *)alloc((u32)size + 4096);
    if (!img) {
        fclose(f);
        return "no memory";
    }
    if (fread(img, 1, size, f) != (size_t)size) {
        fclose(f);
        return "read error";
    }
    fclose(f);
    const u32 *h = (const u32 *)img;
    Job *job = (Job *)(img + size + 1024);
    job->n = 0;
    for (int i = 0; i < 18; i++) {
        const u32 off = h[i], addr = h[18 + i], len = h[36 + i];
        if (!len || !addr) continue;
        job->seg[job->n++] = {(u32)(img + off), addr, len};
    }
    job->bss = h[54];
    job->bssLen = h[55];
    job->entry = h[56];
    // the stub, in MEM2 beside the image
    u8 *stub = (u8 *)((u32)(img + size + 2048 + 31) & ~31u);
    memcpy(stub, (const void *)BootStub, 1024);
    DCFlushRange(img, (u32)size + 4096);
    DCFlushRange(stub, 1024);
    ICInvalidateRange(stub, 1024);
    GX_Flush();
    GX_DrawDone();
    AUDIO_RegisterDMACallback(nullptr);
    AUDIO_StopDMA();
    VIDEO_SetBlack(TRUE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    WPAD_Shutdown();
    fatUnmount("sd");
    IRQ_Disable();
    ((void (*)(Job *))stub)(job);
    return "returned";
}

