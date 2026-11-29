#include "libc/stdlib.h"

#include <atomic>

namespace {
std::atomic<uint32_t> state{1};
}

int bionic_rand() {
    auto previous = state.load(std::memory_order_relaxed);
    uint32_t next;
    do {
        next = previous * 1103515245u + 12345u;
    } while (!state.compare_exchange_weak(previous, next, std::memory_order_relaxed));
    return static_cast<int>(next >> 1);
}

void bionic_srand(unsigned seed) {
    state.store(seed, std::memory_order_relaxed);
}

int rand_r(unsigned* seed) {
    *seed = *seed * 1103515245u + 12345u;
    return static_cast<int>(*seed & 0x7fffffffu);
}

extern "C" BIONIC_CALL int64_t nrand48(unsigned short seed[3]) {
    uint64_t value = uint64_t{seed[0]} | (uint64_t{seed[1]} << 16) | (uint64_t{seed[2]} << 32);
    value = (value * 0x5deece66dULL + 11) & 0xffffffffffffULL;
    seed[0] = static_cast<unsigned short>(value);
    seed[1] = static_cast<unsigned short>(value >> 16);
    seed[2] = static_cast<unsigned short>(value >> 32);
    return static_cast<int64_t>(value >> 17);
}
