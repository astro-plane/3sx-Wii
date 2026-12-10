// Byte-swaps PS2 (little-endian) data files once, right after they are read from the AFS.
// The game reads these by pointer cast, so on big-endian Wii they must be swapped in place.
#include "port/wii_endian.h"
#include "sf33rd/Source/Game/rendering/texgroup_data.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline uint32_t bswap32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}
static inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static void swap32_at(uint8_t* p) { uint32_t v; memcpy(&v, p, 4); v = bswap32(v); memcpy(p, &v, 4); }
static void swap16_at(uint8_t* p) { uint16_t v; memcpy(&v, p, 2); v = bswap16(v); memcpy(p, &v, 2); }

// Swap a table of u32 offsets at `base`. Table length = smallest offset / 4 (entries follow the table).
// Returns the count and leaves offsets in native order.
static uint32_t swap_offset_table(uint8_t* base, uint32_t max_bytes) {
    uint32_t n = max_bytes / 4;
    uint32_t i;
    for (i = 0; i < n; i++) {
        swap32_at(base + i * 4);
        uint32_t off;
        memcpy(&off, base + i * 4, 4);
        if (off != 0 && off / 4 < n) n = off / 4; // table cannot extend into the data it points at
    }
    return n;
}

// Trans table: u32 offsets -> { u16 count; TileMapEntry[count] (4 x u16) }.
static void swap_trans_table(uint8_t* base, uint32_t region_size) {
    uint32_t n = swap_offset_table(base, region_size);
    uint8_t* done = calloc(region_size / 2 + 1, 1);
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        uint32_t off;
        memcpy(&off, base + i * 4, 4);
        if (off + 2 > region_size || (off & 1)) continue;
        if (done && done[off / 2]) continue; // shared entries must only be swapped once
        if (done) done[off / 2] = 1;
        swap16_at(base + off);
        uint16_t count;
        memcpy(&count, base + off, 2);
        if (off + 2 + (uint32_t)count * 8 > region_size) continue;
        for (j = 0; j < (uint32_t)count * 4; j++) swap16_at(base + off + 2 + j * 2);
    }
    free(done);
    printf("[END] trans table n=%u region=%u\n", (unsigned)n, (unsigned)region_size);
}


// ---- character init data (the 25 tables at to_chd in plNN.bin) ----
// 0-9 are animation sequences made of u32 words (swapped whole; the matching structs are mirrored in structs.h),
// the rest are typed arrays of 16-bit fields. Element widths per field are listed per table.
static void swap_range32(uint8_t* b, uint32_t off, uint32_t len) {
    uint32_t i;
    for (i = 0; i + 4 <= len; i += 4) swap32_at(b + off + i);
}
static void swap_range16(uint8_t* b, uint32_t off, uint32_t len) {
    uint32_t i;
    for (i = 0; i + 2 <= len; i += 2) swap16_at(b + off + i);
}
// Array of structs: `spec` is the width in bytes of each field (1 = leave alone), `n` fields per element.
static void swap_struct_array(uint8_t* b, uint32_t off, uint32_t len, const uint8_t* spec, int n) {
    uint32_t elem = 0;
    int i;
    for (i = 0; i < n; i++) elem += spec[i];
    uint32_t pos;
    for (pos = 0; pos + elem <= len; pos += elem) {
        uint32_t p = off + pos;
        for (i = 0; i < n; i++) {
            if (spec[i] == 2) swap16_at(b + p);
            else if (spec[i] == 4) swap32_at(b + p);
            p += spec[i];
        }
    }
}

static void swap_char_data(uint8_t* chd, uint32_t size) {
    enum { N = 25 };
    uint32_t off[N], i, j;
    if (size < N * 4) return;
    for (i = 0; i < N; i++) {
        swap32_at(chd + i * 4);
        memcpy(&off[i], chd + i * 4, 4);
        if (off[i] > size) { printf("[END] char data: bad offset %u\n", (unsigned)off[i]); return; }
    }
    static const uint8_t ovct[] = { 2, 2, 1, 1, 1, 1, 1, 1, 2, 2, 2 }; // OverlapPart
    static const uint8_t rict[] = { 2, 2, 1, 1, 2 };                    // CatchTable
    for (i = 0; i < N; i++) {
        uint32_t end = size;
        for (j = 0; j < N; j++) if (off[j] > off[i] && off[j] < end) end = off[j];
        const uint32_t len = end - off[i];
        switch (i) {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7: case 8: case 9:
            swap_range32(chd, off[i], len); break;                       // nmca..yuca
        case 10: case 11: swap_range16(chd, off[i], len); break;         // stxy, mvxy
        case 12: {                                                       // sernd: u32 offsets, then u16 lists
            uint32_t first;
            swap32_at(chd + off[i]);
            memcpy(&first, chd + off[i], 4);
            if (first >= 4 && first <= len) {
                uint32_t k;
                for (k = 4; k < first; k += 4) swap32_at(chd + off[i] + k);
                swap_range16(chd, off[i] + first, len - first);
            }
            break;
        }
        case 13: swap_struct_array(chd, off[i], len, ovct, 11); break;   // ovct
        case 14: swap_range16(chd, off[i], len); break;                  // ovix
        case 15: swap_struct_array(chd, off[i], len, rict, 5); break;    // rict
        case 16: case 17: case 18: case 19: case 20: case 21: case 22:   // hiit boda hana cata caua atta hosa
            swap_range16(chd, off[i], len); break;
        case 23: break;                                                  // atit: all u8
        case 24: swap_range16(chd, off[i], len); break;                  // prot
        }
    }
    printf("[END] char data swapped (%u bytes, nmca at %u)\n", (unsigned)size, (unsigned)off[0]);
}

extern int Wii_ColorFileType(int fnum);

void Wii_FixupFile(size_t file_num, void* buf, size_t size) {
    int g;
    {
        // ADX music is big-endian by definition and must never be swapped.
        const uint8_t* b = buf;
        if (size >= 8 && b[0] == 0x80 && b[1] == 0x00) {
            const size_t co = ((size_t)b[2] << 8) | b[3];
            if (co >= 2 && co + 4 <= size && memcmp(b + co - 2, "(c)CRI", 6) == 0) {
                return;
            }
        }
    }
    {
        const int ct = Wii_ColorFileType((int)file_num);
        if (ct >= 1 && ct <= 7) { // palette files (types 1-7): plain arrays of little-endian u16
            uint8_t* b = buf;
            size_t i;
            for (i = 0; i + 1 < size; i += 2) swap16_at(b + i);
            printf("[END] color file %u type %d swapped (%u bytes)\n", (unsigned)file_num, ct, (unsigned)size);
            return;
        }
    }
    for (g = 1; g < TEXGROUP_COUNT; g++) {
        const TexGroupData* d = &texgrpdat[g];
        if (d->apfn != (int)file_num) continue;
        uint8_t* b = buf;
        uint32_t tex_end = (d->mode == TEXGROUP_MODE_CHARACTER) ? d->to_chd : (uint32_t)size;
        if (d->to_tex >= size || tex_end > size) return;
        swap_trans_table(b, d->to_tex);
        swap_offset_table(b + d->to_tex, tex_end - d->to_tex);
        if (d->mode == TEXGROUP_MODE_CHARACTER) swap_char_data(b + d->to_chd, (uint32_t)(size - d->to_chd));
        return;
    }
}
