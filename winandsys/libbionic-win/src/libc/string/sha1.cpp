#include <cstdint>
#include "export.h"
#include <cstring>

namespace {

// FIPS 180-1 SHA-1. Context layout matches AOSP's SHA_CTX consumers:
// h0..h4, Nl/Nh bit counts, data buffer, num pending bytes.
struct Sha1Context {
    uint32_t h[5];
    uint64_t total_bits;
    unsigned char block[64];
    size_t block_len;
};

uint32_t rol(uint32_t value, int bits) { return (value << bits) | (value >> (32 - bits)); }

void transform(uint32_t state[5], const unsigned char block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = (uint32_t{block[i * 4]} << 24) | (uint32_t{block[i * 4 + 1]} << 16) |
               (uint32_t{block[i * 4 + 2]} << 8) | uint32_t{block[i * 4 + 3]};
    }
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f = 0, k = 0;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
        const uint32_t temp = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = temp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

Sha1Context* context(void* ctx) { return static_cast<Sha1Context*>(ctx); }

} // namespace

extern "C" BIONIC_CALL void SHA1Init(void* ctx) {
    auto* state = context(ctx);
    state->h[0] = 0x67452301u;
    state->h[1] = 0xEFCDAB89u;
    state->h[2] = 0x98BADCFEu;
    state->h[3] = 0x10325476u;
    state->h[4] = 0xC3D2E1F0u;
    state->total_bits = 0;
    state->block_len = 0;
}

extern "C" BIONIC_CALL void SHA1Update(void* ctx, const void* data, size_t length) {
    auto* state = context(ctx);
    const auto* bytes = static_cast<const unsigned char*>(data);
    state->total_bits += static_cast<uint64_t>(length) * 8;
    while (length) {
        const size_t take = 64 - state->block_len < length ? 64 - state->block_len : length;
        std::memcpy(state->block + state->block_len, bytes, take);
        state->block_len += take;
        bytes += take;
        length -= take;
        if (state->block_len == 64) {
            transform(state->h, state->block);
            state->block_len = 0;
        }
    }
}

extern "C" BIONIC_CALL void SHA1Final(unsigned char digest[20], void* ctx) {
    auto* state = context(ctx);
    const uint64_t bits = state->total_bits;
    const unsigned char pad = 0x80;
    // Feed padding through the block machinery without touching total_bits.
    auto feed = [&](const unsigned char* data, size_t length) {
        while (length) {
            const size_t take = 64 - state->block_len < length ? 64 - state->block_len : length;
            std::memcpy(state->block + state->block_len, data, take);
            state->block_len += take;
            data += take;
            length -= take;
            if (state->block_len == 64) {
                transform(state->h, state->block);
                state->block_len = 0;
            }
        }
    };
    feed(&pad, 1);
    unsigned char zero = 0;
    while (state->block_len != 56) feed(&zero, 1);
    unsigned char length_bytes[8];
    for (int i = 0; i < 8; ++i) length_bytes[i] = static_cast<unsigned char>(bits >> (56 - i * 8));
    feed(length_bytes, 8);
    for (int i = 0; i < 5; ++i) {
        digest[i * 4] = static_cast<unsigned char>(state->h[i] >> 24);
        digest[i * 4 + 1] = static_cast<unsigned char>(state->h[i] >> 16);
        digest[i * 4 + 2] = static_cast<unsigned char>(state->h[i] >> 8);
        digest[i * 4 + 3] = static_cast<unsigned char>(state->h[i]);
    }
}

extern "C" BIONIC_CALL void SHA1Transform(void* ctx, const unsigned char* data) {
    // AOSP signature: void SHA1Transform(SHA_CTX*, const unsigned char data[64]).
    auto* state = context(ctx);
    transform(state->h, data);
}
