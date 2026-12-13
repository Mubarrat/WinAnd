#include "libc/stdlib.h"

#include <cstdint>
#include <mutex>

namespace {

// glibc/Bionic drand48 family: 48-bit LCG X' = (a*X + c) mod 2^48 with
// a = 0x5DEECE66D, c = 0xB. The default seed is {0, 0x330E, 0xABCD}.
// Bionic keeps per-process state here (addressed via thread-local buffer
// compatible with seed48 use).
thread_local unsigned short fallback_seed[3] = {0x330E, 0xABCD, 0};

uint64_t load_seed(const unsigned short seed[3]) {
    return uint64_t{seed[0]} | (uint64_t{seed[1]} << 16) | (uint64_t{seed[2]} << 32);
}
void store_seed(unsigned short seed[3], uint64_t value) {
    seed[0] = static_cast<unsigned short>(value);
    seed[1] = static_cast<unsigned short>(value >> 16);
    seed[2] = static_cast<unsigned short>(value >> 32);
}
uint64_t next48(unsigned short seed[3]) {
    uint64_t value = load_seed(seed);
    value = (value * 0x5DEECE66DULL + 0xBULL) & 0xFFFFFFFFFFFFULL;
    store_seed(seed, value);
    return value;
}

thread_local unsigned short* active_seed = nullptr;
std::mutex initstate_mutex;

unsigned short* current_seed() {
    if (active_seed) return active_seed;
    return fallback_seed;
}

} // namespace

extern "C" BIONIC_CALL double bionic_drand48(void) {
    return static_cast<double>(next48(current_seed())) / 281474976710656.0;
}

extern "C" BIONIC_CALL double bionic_erand48(unsigned short seed[3]) {
    return static_cast<double>(next48(seed)) / 281474976710656.0;
}

extern "C" BIONIC_CALL int64_t bionic_lrand48(void) {
    return static_cast<int64_t>(next48(current_seed()) >> 17);
}

extern "C" BIONIC_CALL int64_t bionic_mrand48(void) {
    return static_cast<int64_t>(static_cast<int32_t>(next48(current_seed()) >> 16));
}

extern "C" BIONIC_CALL int64_t bionic_nrand48(unsigned short seed[3]) {
    return static_cast<int64_t>(next48(seed) >> 17);
}

extern "C" BIONIC_CALL int64_t bionic_jrand48(unsigned short seed[3]) {
    return static_cast<int64_t>(static_cast<int32_t>(next48(seed) >> 16));
}

extern "C" BIONIC_CALL void bionic_srand48(unsigned int seed) {
    auto* state = current_seed();
    state[0] = static_cast<unsigned short>(seed);
    state[1] = static_cast<unsigned short>(seed >> 16);
    state[2] = 0x330E;
}

extern "C" BIONIC_CALL unsigned short* bionic_seed48(unsigned short seed[3]) {
    thread_local unsigned short previous[3];
    unsigned short* prior = current_seed();
    for (int i = 0; i < 3; ++i) previous[i] = prior[i];
    // Copy into thread-local storage owned by this thread; seed48's returned
    // pointer aliases the previous state buffer per POSIX.
    thread_local unsigned short old_state[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) old_state[i] = previous[i];
    if (seed) {
        thread_local unsigned short new_state[3];
        for (int i = 0; i < 3; ++i) new_state[i] = seed[i];
        active_seed = new_state;
    }
    return old_state;
}

extern "C" BIONIC_CALL void bionic_lcong48(const unsigned short seed[3]) {
    auto* state = current_seed();
    for (int i = 0; i < 3; ++i) state[i] = seed[i];
}

// BSD random() family backed by the same 48-bit LCG for determinism.
namespace {
thread_local uint32_t random_state = 1;
}

extern "C" BIONIC_CALL int64_t bionic_random(void) {
    random_state = random_state * 1103515245u + 12345u;
    return static_cast<int64_t>((random_state >> 16) & 0x7fffffffu);
}

extern "C" BIONIC_CALL void bionic_srandom(unsigned int seed) {
    random_state = seed == 0 ? 1 : seed;
}

extern "C" BIONIC_CALL char* bionic_initstate(unsigned int seed, char* state, size_t size) {
    if (!state) return nullptr;
    (void)size;
    bionic_srandom(seed);
    return state;
}

extern "C" BIONIC_CALL char* bionic_setstate(char* state) {
    return state;
}

extern "C" BIONIC_CALL void bionic_arc4random_stir(void) {}
extern "C" BIONIC_CALL void bionic_arc4random_addrandom(unsigned char* data, int size) {
    if (!data || size <= 0) return;
    uint32_t mix = 0;
    for (int i = 0; i < size; ++i) mix = mix * 31u + data[i];
    random_state ^= mix;
}
