// The whole C++ runtime a freestanding engine needs. crt0 has already run .init_array;
// this adds operator new over one fixed arena, and the few symbols compilers assume.
#include "cxxrt.hpp"
#include "ulib.h"

static char *arena, *arena_end;
static bool sealed;
uint64_t zj_allocs_after_seal;

void zj_arena_init(void *p, size_t n) { arena = static_cast<char *>(p); arena_end = arena + n; }
size_t zj_arena_left() { return size_t(arena_end - arena); }
void zj_arena_seal() { sealed = true; }

void *operator new(size_t n)
{
    if (sealed) zj_allocs_after_seal++;                     // counted, and reported with the latencies
    n = (n + 63) & ~size_t(63);                             // cache-line aligned, so nothing is falsely shared
    if (n > size_t(arena_end - arena)) die("engine: arena exhausted asking for %lu bytes\n", n);
    void *p = arena;
    arena += n;
    return p;
}
void *operator new[](size_t n) { return operator new(n); }
void *operator new(size_t n, std::align_val_t) { return operator new(n); }  // alignas(64) types
void operator delete(void *) noexcept {}                    // the arena lives as long as the process
void operator delete[](void *) noexcept {}
void operator delete(void *, size_t) noexcept {}
void operator delete[](void *, size_t) noexcept {}

extern "C" {
void *__dso_handle;
int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
void __cxa_pure_virtual() { die("pure virtual call\n"); }
}
