#include <Windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdlib>

#include "libc/stdlib.h"
#include "libc/sys/random.h"
#include "libc/errno.h"

int64_t getrandom(void* buffer, size_t size, unsigned int flags) {
    if ((flags & ~(GRND_NONBLOCK | GRND_RANDOM | GRND_INSECURE)) ||
        ((flags & GRND_RANDOM) && (flags & GRND_INSECURE))) {
        errno = 22;
        return -1;
    }
    if (!size) return 0;
    if (!buffer) {
        errno = 14;
        return -1;
    }
    constexpr size_t max_transfer = 0x7ffff000;
    constexpr size_t chunk_size = 1024 * 1024;
    const size_t requested = (std::min)(size, max_transfer);
    size_t written = 0;
    auto* bytes = static_cast<unsigned char*>(buffer);
    while (written < requested) {
        const auto chunk = static_cast<ULONG>((std::min)(requested - written, chunk_size));
        if (BCryptGenRandom(nullptr, bytes + written, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            if (written) break;
            errno = 5;
            return -1;
        }
        written += chunk;
    }
    return static_cast<int64_t>(written);
}

int getentropy(void* buffer, size_t size) {
    if (size > 256) {
        errno = 5;
        return -1;
    }
    return getrandom(buffer, size, 0) < 0 ? -1 : 0;
}

void arc4random_buf(void* buffer, size_t size) {
    auto* output = static_cast<unsigned char*>(buffer);
    while (size) {
        const auto written = getrandom(output, size, 0);
        if (written <= 0) bionic_abort();
        output += written;
        size -= static_cast<size_t>(written);
    }
}

uint32_t arc4random(void) {
    uint32_t value;
    arc4random_buf(&value, sizeof(value));
    return value;
}

uint32_t arc4random_uniform(uint32_t bound) {
    if (bound < 2) return 0;
    const uint32_t threshold = (uint32_t{0} - bound) % bound;
    uint32_t value;
    do {
        value = arc4random();
    } while (value < threshold);
    return value % bound;
}
