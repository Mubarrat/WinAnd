#include <cstdint>
#include "export.h"
#include <cstring>

namespace {
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decode_value(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}
} // namespace

extern "C" BIONIC_CALL int bionic___b64_ntop(const unsigned char* source, size_t source_length,
                                             char* target, size_t target_length) {
    if (!source || !target) return -1;
    const size_t needed = ((source_length + 2) / 3) * 4 + 1;
    if (target_length < needed) return -1;
    size_t out = 0;
    size_t i = 0;
    while (i + 3 <= source_length) {
        const uint32_t triple = (uint32_t{source[i]} << 16) | (uint32_t{source[i + 1]} << 8) | source[i + 2];
        target[out++] = kAlphabet[(triple >> 18) & 63];
        target[out++] = kAlphabet[(triple >> 12) & 63];
        target[out++] = kAlphabet[(triple >> 6) & 63];
        target[out++] = kAlphabet[triple & 63];
        i += 3;
    }
    const size_t remaining = source_length - i;
    if (remaining == 1) {
        const uint32_t triple = uint32_t{source[i]} << 16;
        target[out++] = kAlphabet[(triple >> 18) & 63];
        target[out++] = kAlphabet[(triple >> 12) & 63];
        target[out++] = '=';
        target[out++] = '=';
    } else if (remaining == 2) {
        const uint32_t triple = (uint32_t{source[i]} << 16) | (uint32_t{source[i + 1]} << 8);
        target[out++] = kAlphabet[(triple >> 18) & 63];
        target[out++] = kAlphabet[(triple >> 12) & 63];
        target[out++] = kAlphabet[(triple >> 6) & 63];
        target[out++] = '=';
    }
    target[out] = '\0';
    return static_cast<int>(out);
}

extern "C" BIONIC_CALL int bionic___b64_pton(const char* source, unsigned char* target, size_t target_length) {
    if (!source) return -1;
    size_t out = 0;
    int accumulator = 0;
    int bits = 0;
    for (const unsigned char* cursor = reinterpret_cast<const unsigned char*>(source); *cursor; ++cursor) {
        const unsigned char ch = *cursor;
        if (ch == '=') break;
        if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t') continue;
        const int value = decode_value(ch);
        if (value < 0) return -1;
        accumulator = (accumulator << 6) | value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out >= target_length) return -1;
            if (!target) return -1;
            target[out++] = static_cast<unsigned char>(accumulator >> bits);
            accumulator &= bits ? ((1 << bits) - 1) : 0;
        }
    }
    return static_cast<int>(out);
}
