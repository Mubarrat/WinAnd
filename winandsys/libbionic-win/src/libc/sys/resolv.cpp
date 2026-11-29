#include "libc/resolv.h"

#include <limits.h>

int __b64_ntop(const unsigned char* source, size_t size, char* destination, size_t capacity) {
    constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const size_t groups = size / 3 + (size % 3 != 0);
    if (groups > INT_MAX / 4 || !capacity || groups > (capacity - 1) / 4)
        return -1;

    char* output = destination;
    while (size >= 3) {
        *output++ = alphabet[source[0] >> 2];
        *output++ = alphabet[((source[0] & 3) << 4) | (source[1] >> 4)];
        *output++ = alphabet[((source[1] & 15) << 2) | (source[2] >> 6)];
        *output++ = alphabet[source[2] & 63];
        source += 3;
        size -= 3;
    }
    if (size) {
        const unsigned next = size == 2 ? source[1] : 0;
        *output++ = alphabet[source[0] >> 2];
        *output++ = alphabet[((source[0] & 3) << 4) | (next >> 4)];
        *output++ = size == 2 ? alphabet[(next & 15) << 2] : '=';
        *output++ = '=';
    }
    *output = '\0';
    return static_cast<int>(groups * 4);
}
