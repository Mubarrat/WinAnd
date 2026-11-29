#include <bit>
#include <cfenv>

#include "libc/stdlib.h"
#include "libc/errno.h"

namespace {
using Bits = unsigned __int128;
constexpr Bits implicit_bit = Bits{1} << 112;
constexpr Bits fraction_mask = implicit_bit - 1;
constexpr Bits sign_mask = Bits{1} << 127;
constexpr int bias = 16383;
constexpr int special = 32767;

int normalize(Bits& significand, int exponent) {
    if (exponent) {
        significand |= implicit_bit;
        return exponent;
    }
    const auto upper = static_cast<uint64_t>(significand >> 64);
    const int shift = upper ? std::countl_zero(upper) - 15
                            : std::countl_zero(static_cast<uint64_t>(significand)) + 49;
    significand <<= shift;
    return 1 - shift;
}

bool round_away(Bits sign, int mode) {
    return (mode == FE_UPWARD && !sign) || (mode == FE_DOWNWARD && sign);
}

bionic_long_double pack(Bits bits) {
    return std::bit_cast<bionic_long_double>(bits);
}
}

bionic_long_double bionic_frexpl(bionic_long_double value, int* exponent) {
    const Bits bits = std::bit_cast<Bits>(value);
    const int field = static_cast<int>((bits >> 112) & special);
    Bits significand = bits & fraction_mask;
    *exponent = 0;
    if (field == special || (!field && !significand)) return value;
    *exponent = normalize(significand, field) - bias + 1;
    return pack((bits & sign_mask) | (Bits{bias - 1} << 112) | (significand & fraction_mask));
}

bionic_long_double bionic_ldexpl(bionic_long_double value, int power) {
    const Bits bits = std::bit_cast<Bits>(value);
    const Bits sign = bits & sign_mask;
    const int field = static_cast<int>((bits >> 112) & special);
    Bits significand = bits & fraction_mask;
    if (field == special || (!field && !significand)) return value;
    const int64_t target = static_cast<int64_t>(normalize(significand, field)) + power;
    if (target >= special) {
        const int mode = std::fegetround();
        const bool infinity = mode == FE_TONEAREST || round_away(sign, mode);
        errno = 34;
        std::feraiseexcept(FE_OVERFLOW | FE_INEXACT);
        const Bits boundary = Bits{special} << 112;
        return pack(sign | (infinity ? boundary : boundary - 1));
    }
    if (target > 0)
        return pack(sign | (static_cast<Bits>(target) << 112) | (significand & fraction_mask));

    const int64_t shift = 1 - target;
    Bits rounded = shift <= 113 ? significand >> shift : 0;
    const Bits discarded = shift <= 113 ? significand & ((Bits{1} << shift) - 1) : significand;
    if (discarded) {
        const int mode = std::fegetround();
        const Bits halfway = shift <= 113 ? Bits{1} << (shift - 1) : 0;
        if (round_away(sign, mode) || (mode == FE_TONEAREST && halfway &&
            (discarded > halfway || (discarded == halfway && (rounded & 1))))) ++rounded;
        if (rounded < implicit_bit) {
            errno = 34;
            std::feraiseexcept(FE_UNDERFLOW | FE_INEXACT);
        } else {
            std::feraiseexcept(FE_INEXACT);
        }
    }
    return pack(sign | rounded);
}
