// Big allocations (>= 64 KB: the assets pack, tables, pictures) from the Wii's 64 MB MEM2; small ones stay in newlib's MEM1 heap.
// As wii/mem2.cpp, and also for C: the game is C and mallocs the assets pack, so the linker wraps malloc, calloc, realloc and free
// (-Wl,--wrap=...). A first-fit free list, address ordered, with merging.
#include <gccore.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

extern "C" {
void *__real_malloc(size_t);
void __real_free(void *);
void *__real_realloc(void *, size_t);
void *__real_calloc(size_t, size_t);
}

namespace {
struct Block { size_t size; Block *next; uint8_t pad[24]; }; // 32 bytes: the payload stays 32-byte aligned
constexpr size_t kBig = 64 * 1024;
uint8_t *g_lo, *g_hi;
Block *g_free;
size_t g_used, g_peak;

void Init() {
    g_lo = static_cast<uint8_t *>(SYS_GetArena2Lo());
    g_hi = static_cast<uint8_t *>(SYS_GetArena2Hi());
    g_lo = reinterpret_cast<uint8_t *>((reinterpret_cast<uintptr_t>(g_lo) + 31) & ~uintptr_t(31));
    SYS_SetArena2Lo(g_hi); // ours now
    g_free = reinterpret_cast<Block *>(g_lo);
    g_free->size = static_cast<size_t>(g_hi - g_lo);
    g_free->next = nullptr;
}
bool Ours(void *p) { return g_lo && p >= g_lo && p < g_hi; }

void *Big(size_t n) {
    if (!g_lo) Init();
    n = ((n + 31) & ~size_t(31)) + sizeof(Block);
    for (Block **at = &g_free; *at; at = &(*at)->next) {
        Block *b = *at;
        if (b->size < n) continue;
        if (b->size - n >= 2 * sizeof(Block)) {
            Block *rest = reinterpret_cast<Block *>(reinterpret_cast<uint8_t *>(b) + n);
            rest->size = b->size - n; rest->next = b->next; b->size = n; *at = rest;
        } else {
            *at = b->next;
        }
        g_used += b->size; if (g_used > g_peak) g_peak = g_used;
        return reinterpret_cast<uint8_t *>(b) + sizeof(Block);
    }
    return nullptr;
}
size_t PayloadSize(void *p) { return reinterpret_cast<Block *>(static_cast<uint8_t *>(p) - sizeof(Block))->size - sizeof(Block); }
void Release(void *p) {
    Block *b = reinterpret_cast<Block *>(static_cast<uint8_t *>(p) - sizeof(Block));
    g_used -= b->size;
    Block **at = &g_free;
    while (*at && *at < b) at = &(*at)->next;
    b->next = *at; *at = b;
    if (b->next && reinterpret_cast<uint8_t *>(b) + b->size == reinterpret_cast<uint8_t *>(b->next)) { b->size += b->next->size; b->next = b->next->next; }
    if (at != &g_free) {
        Block *prev = reinterpret_cast<Block *>(reinterpret_cast<uint8_t *>(at) - offsetof(Block, next));
        if (reinterpret_cast<uint8_t *>(prev) + prev->size == reinterpret_cast<uint8_t *>(b)) { prev->size += b->size; prev->next = b->next; }
    }
}
} // namespace

size_t Mem2Used() { return g_used; }
size_t Mem2Peak() { return g_peak; }

extern "C" {
void *__wrap_malloc(size_t n) {
    void *p = n >= kBig ? Big(n) : nullptr;
    return p ? p : __real_malloc(n);
}
void __wrap_free(void *p) {
    if (!p) return;
    if (Ours(p)) Release(p); else __real_free(p);
}
void *__wrap_calloc(size_t a, size_t b) {
    const size_t n = a * b;
    if (a && n / a != b) return nullptr;
    if (n >= kBig) {
        if (void *p = Big(n)) { memset(p, 0, n); return p; }
    }
    return __real_calloc(a, b);
}
void *__wrap_realloc(void *p, size_t n) {
    if (!p) return __wrap_malloc(n);
    if (!n) { __wrap_free(p); return nullptr; }
    if (!Ours(p)) return __real_realloc(p, n); // (a MEM1 block stays in MEM1)
    const size_t old = PayloadSize(p);
    if (n <= old) return p;
    void *q = __wrap_malloc(n);
    if (!q) return nullptr;
    memcpy(q, p, old);
    Release(p);
    return q;
}
}

void *operator new(size_t n) {
    void *p = __wrap_malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void *operator new[](size_t n) { return operator new(n); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return __wrap_malloc(n ? n : 1); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return __wrap_malloc(n ? n : 1); }
void operator delete(void *p) noexcept { __wrap_free(p); }
void operator delete[](void *p) noexcept { __wrap_free(p); }
void operator delete(void *p, size_t) noexcept { __wrap_free(p); }
void operator delete[](void *p, size_t) noexcept { __wrap_free(p); }
