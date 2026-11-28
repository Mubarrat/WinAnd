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
