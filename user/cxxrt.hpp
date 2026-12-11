#pragma once
#include <stddef.h>
#include <stdint.h>

void zj_arena_init(void *p, size_t n);
size_t zj_arena_left();
void zj_arena_seal();                                       // start-up is over: allocations now are a bug
extern uint64_t zj_allocs_after_seal;

namespace std { enum class align_val_t : size_t {}; }      // there is no <new> here to declare it

inline void *operator new(size_t, void *p) noexcept { return p; }
