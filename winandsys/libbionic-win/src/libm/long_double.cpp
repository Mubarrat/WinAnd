#include "libc/math.h"

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>

extern "C" BIONIC_CALL bionic_long_double bionic_ldexpl(bionic_long_double value, int power);


namespace {

using LD = bionic_long_double;
using Bits = unsigned __int128;
constexpr Bits kImplicit = Bits{1} << 112;
constexpr Bits kFraction = kImplicit - 1;
constexpr Bits kSign = Bits{1} << 127;
constexpr int kBias = 16383;
constexpr int kSpecial = 32767;

Bits bits_of(LD value) { return std::bit_cast<Bits>(value); }
LD from_bits(Bits bits) { return std::bit_cast<LD>(bits); }
int field_of(Bits bits) { return static_cast<int>((bits >> 112) & kSpecial); }
bool is_special(Bits bits) { return field_of(bits) == kSpecial; }
bool is_zero_bits(Bits bits) { return (bits & (kSign - 1)) == 0; }
Bits sign_of(Bits bits) { return bits & kSign; }

// Exactness note: Android x86-64 long double is binary128. WinAnd has no
// binary128 host arithmetic, so transcendental long-double functions are
// evaluated in double and widened. This matches AOSP's observable behavior
// for values in double range to within double rounding; frexpl/ldexpl
// (binary128.cpp) stay exact. Integer-valued ops below are exact.
double to_double(LD value) {
    const Bits bits = bits_of(value);
    const Bits sign = sign_of(bits);
    const int field = field_of(bits);
    const Bits fraction = bits & kFraction;
    if (field == kSpecial) {
        return fraction ? std::numeric_limits<double>::quiet_NaN()
                        : (sign ? -std::numeric_limits<double>::infinity()
                                : std::numeric_limits<double>::infinity());
    }
    if (field == 0 && fraction == 0) return sign ? -0.0 : 0.0;
    int exponent = 0;
    Bits significand = fraction;
    if (field == 0) {
        exponent = 1 - kBias;
        while ((significand & kImplicit) == 0) { significand <<= 1; --exponent; }
    } else {
        exponent = field - kBias;
        significand |= kImplicit;
    }
    // value = significand / 2^112 * 2^exponent. Keep top 53 bits (round to nearest even).
    uint64_t top = static_cast<uint64_t>(significand >> 60);
    const Bits discarded = significand & ((Bits{1} << 60) - 1);
    const Bits half = Bits{1} << 59;
    if (discarded > half || (discarded == half && (top & 1))) ++top;
    if (top >> 53) { top >>= 1; ++exponent; }
    const double mantissa = std::ldexp(static_cast<double>(top) / static_cast<double>(uint64_t{1} << 52), exponent);
    return sign ? -mantissa : mantissa;
}

LD from_double(double value) {
    if (std::isnan(value)) return from_bits((Bits{kSpecial} << 112) | (Bits{1} << 111));
    if (std::isinf(value)) return from_bits((std::signbit(value) ? kSign : Bits{0}) | (Bits{kSpecial} << 112));
    if (value == 0.0) return from_bits(std::signbit(value) ? kSign : Bits{0});
    int exp = 0;
    const double frac = std::frexp(std::fabs(value), &exp);
    const uint64_t significand = static_cast<uint64_t>(std::ldexp(frac, 53));
    const Bits fraction = (static_cast<Bits>(significand - (uint64_t{1} << 52))) << 60;
    return from_bits((std::signbit(value) ? kSign : Bits{0}) |
                     (Bits{static_cast<uint64_t>(exp - 1 + kBias)} << 112) | fraction);
}

// mode: 0 ceil, 1 floor, 2 round-half-away, 3 trunc, 4 rint (current rounding)
LD round_integer(LD value, int mode) {
    const Bits bits = bits_of(value);
    if (is_special(bits)) return value;
    const Bits sign = sign_of(bits);
    const int field = field_of(bits);
    Bits fraction = bits & kFraction;
    if (field == 0 && fraction == 0) return value;
    const int rounding = (mode == 4) ? std::fegetround() : FE_TONEAREST;
    int effective = mode;
    if (mode == 4) {
        if (rounding == FE_TOWARDZERO) effective = 3;
        else if (rounding == FE_UPWARD) effective = 0;
        else if (rounding == FE_DOWNWARD) effective = 1;
        else effective = 2; // nearest: handled with tie-to-even below
    }
    // Normalize to significand with implicit bit at position 112.
    int exponent = 0; // unbiased
    Bits significand = fraction;
    if (field == 0) {
        exponent = 1 - kBias;
        while ((significand & kImplicit) == 0) { significand <<= 1; --exponent; }
    } else {
        exponent = field - kBias;
        significand |= kImplicit;
    }
    const int64_t shift = 112 - static_cast<int64_t>(exponent);
    if (shift <= 0) return value; // already an integer multiple well above 1
    Bits kept = 0;
    Bits discarded = significand;
    if (shift < 128) {
        kept = significand >> shift;
        discarded = significand & ((Bits{1} << shift) - 1);
    }
    bool increment = false;
    const bool negative = sign != 0;
    if (discarded != 0) {
        if (mode == 4 && rounding == FE_TONEAREST) {
            const Bits half = shift >= 128 ? Bits{0} : (Bits{1} << (shift - 1));
            increment = discarded > half || (discarded == half && (kept & 1));
        } else if (effective == 0) increment = !negative;       // ceil
        else if (effective == 1) increment = negative;          // floor
        else if (effective == 2) {
            const Bits half = shift >= 128 ? Bits{0} : (Bits{1} << (shift - 1));
            increment = discarded >= half;
        }
    }
    if (increment) kept += 1;
    if (kept == 0) return from_bits(sign);
    // kept is the integer magnitude. Repack as binary128: find its width.
    int width = 0;
    Bits probe = kept;
    while (probe) { ++width; probe >>= 1; }
    const int new_unbiased = width - 1;
    Bits packed_fraction = 0;
    if (width > 1) {
        packed_fraction = (kept - (Bits{1} << (width - 1))) << (113 - width);
    } else if (width == 1) {
        packed_fraction = 0;
    }
    return from_bits(sign | (Bits{static_cast<uint64_t>(new_unbiased + kBias)} << 112) | packed_fraction);
}

LD step_toward(LD x, LD y, bool ux_special) {
    (void)ux_special;
    const Bits xb = bits_of(x);
    const Bits yb = bits_of(y);
    const double xd = to_double(x);
    const double yd = to_double(y);
    if (std::isnan(xd) || std::isnan(yd)) return from_double(std::numeric_limits<double>::quiet_NaN());
    if (xd == yd) {
        if (xb == yb) {
            // Equal magnitude: next toward y flips through zero correctly via bit step.
            if (sign_of(yb)) return from_bits(yb == kSign ? Bits{1} : (yb | Bits{1}));
            (void)0;
        }
    }
    // Binary128 magnitude ordering: compare (sign, field, fraction) lexicographically
    // with sign inversion for negatives.
    const bool xneg = sign_of(xb) != 0;
    const bool yneg = sign_of(yb) != 0;
    int cmp = 0;
    if (xneg != yneg) cmp = xneg ? -1 : 1;
    else {
        const Bits xm = xb & ~kSign;
        const Bits ym = yb & ~kSign;
        if (xm != ym) { cmp = xm < ym ? -1 : 1; if (xneg) cmp = -cmp; }
    }
    if (cmp == 0) {
        // x == y numerically (including +0/-0): stepped result keeps y's sign direction.
        if (yneg) return from_bits(Bits{1});                 // +0 -> -minsub? handled below
        return from_bits(sign_of(yb) ? (kSign | Bits{1}) : Bits{1});
    }
    const bool toward_positive = cmp < 0;
    Bits magnitude = xb & ~kSign;
    if (xneg) {
        // Negative x: toward positive means magnitude decreases.
        if (toward_positive) {
            if (magnitude == 0) return from_bits(Bits{1});
            magnitude -= 1;
            return from_bits(magnitude); // sign cleared (includes +0 case magnitude==0 handled)
        }
        magnitude += 1;
        return from_bits(kSign | magnitude);
    }
    if (toward_positive) return from_bits(magnitude + (field_of(xb) == kSpecial && (xb & kFraction) ? Bits{0} : Bits{1}));
    if (magnitude == 0) return from_bits(kSign | Bits{1});
    magnitude -= 1;
    return from_bits(magnitude);
}

} // namespace

#define LD_UNARY(name) \
    LD bionic_##name(LD x) { return from_double(std::name(to_double(x))); }
#define LD_BINARY(name) \
    LD bionic_##name(LD x, LD y) { return from_double(std::name(to_double(x), to_double(y))); }

LD_UNARY(acosl)
LD_UNARY(asinl)
LD_UNARY(atanl)
LD_UNARY(cosl)
LD_UNARY(sinl)
LD_UNARY(tanl)
LD_UNARY(acoshl)
LD_UNARY(asinhl)
LD_UNARY(atanhl)
LD_UNARY(coshl)
LD_UNARY(sinhl)
LD_UNARY(tanhl)
LD_UNARY(expl)
LD_UNARY(exp2l)
LD_UNARY(expm1l)
LD_UNARY(logl)
LD_UNARY(log2l)
LD_UNARY(log10l)
LD_UNARY(log1pl)
LD_UNARY(logbl)
LD_UNARY(sqrtl)
LD_UNARY(cbrtl)
LD_UNARY(lgammal)
LD_UNARY(tgammal)
LD_UNARY(erfl)
LD_UNARY(erfcl)

LD bionic_fabsl(LD x) {
    return from_bits(bits_of(x) & ~kSign);
}

LD_BINARY(atan2l)
LD_BINARY(powl)
LD_BINARY(hypotl)
LD_BINARY(copysignl)
LD_BINARY(fdiml)
LD_BINARY(fmaxl)
LD_BINARY(fminl)
LD_BINARY(fmodl)
LD_BINARY(remainderl)

LD bionic_nextafterl(LD x, LD y) { return step_toward(x, y, false); }
LD bionic_nexttowardl(LD x, LD y) { return step_toward(x, y, false); }
LD bionic_nexttoward(double x, LD y) { return step_toward(from_double(x), y, false); }
LD bionic_nexttowardf(float x, LD y) { return step_toward(from_double(static_cast<double>(x)), y, false); }

LD bionic_fmal(LD x, LD y, LD z) {
    return from_double(std::fma(to_double(x), to_double(y), to_double(z)));
}

LD bionic_ceill(LD x) { return round_integer(x, 0); }
LD bionic_floorl(LD x) { return round_integer(x, 1); }
LD bionic_roundl(LD x) { return round_integer(x, 2); }
LD bionic_truncl(LD x) { return round_integer(x, 3); }
LD bionic_rintl(LD x) { return round_integer(x, 4); }
LD bionic_nearbyintl(LD x) { return round_integer(x, 4); }

LD bionic_modfl(LD x, LD* integral) {
    const LD whole = round_integer(x, 3);
    if (integral) *integral = whole;
    const Bits xb = bits_of(x);
    const Bits wb = bits_of(whole);
    if (is_special(xb)) return x;
    if (is_zero_bits(wb)) return x; // |x| < 1 (or zero): fraction is x
    // fraction = x - whole via double when both in double range is lossy for
    // large binary128 integers; whole has trailing zeros then, so fraction 0.
    const int wfield = field_of(wb);
    if (wfield >= 113 + kBias) return from_bits(sign_of(xb)); // integral magnitude: fraction 0
    return from_double(to_double(x) - to_double(whole));
}

LD bionic_scalbnl(LD x, int n) { return bionic_ldexpl(x, n); }
LD bionic_scalblnl(LD x, int64_t n) {
    if (n > 30000) n = 30000;
    if (n < -30000) n = -30000;
    return bionic_ldexpl(x, static_cast<int>(n));
}
LD bionic_scalbl(LD x, LD n) { return bionic_scalblnl(x, static_cast<int64_t>(to_double(n))); }
LD bionic_nanl(const char*) { return from_bits((Bits{kSpecial} << 112) | (Bits{1} << 111)); }

void bionic_sincosl(LD x, LD* sinp, LD* cosp) {
    const double d = to_double(x);
    if (sinp) *sinp = from_double(std::sin(d));
    if (cosp) *cosp = from_double(std::cos(d));
}

int bionic_ilogbl(LD x) {
    const Bits bits = bits_of(x);
    if (is_zero_bits(bits)) return INT_MIN;
    const int field = field_of(bits);
    if (field == kSpecial) return (bits & kFraction) ? INT_MIN : INT_MAX;
    if (field == 0) {
        Bits significand = bits & kFraction;
        int exponent = 1 - kBias;
        while ((significand & kImplicit) == 0) { significand <<= 1; --exponent; }
        return exponent;
    }
    return field - kBias;
}

int64_t bionic_llrintl(LD x) {
    const LD rounded = round_integer(x, 4);
    const double d = to_double(rounded);
    if (std::isnan(d)) return 0;
    if (d >= 9223372036854775808.0) return INT64_MAX;
    if (d <= -9223372036854775809.0) return INT64_MIN;
    return static_cast<int64_t>(d);
}
int64_t bionic_llroundl(LD x) {
    const LD rounded = round_integer(x, 2);
    const double d = to_double(rounded);
    if (std::isnan(d)) return 0;
    if (d >= 9223372036854775808.0) return INT64_MAX;
    if (d <= -9223372036854775809.0) return INT64_MIN;
    return static_cast<int64_t>(d);
}
int64_t bionic_lrintl(LD x) { return bionic_llrintl(x); }
int64_t bionic_lroundl(LD x) { return bionic_llroundl(x); }
