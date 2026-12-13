#include "libc/complex.h"

#include <bit>
#include <cmath>
#include <complex>
#include <limits>

// Branch-cut faithful versions follow C11 Annex G via host <complex> where
// available; MSVC <complex> implements the principal branches for these.

extern "C" BIONIC_CALL double bionic_cabs(bionic_double_complex z) {
    return std::abs(std::complex<double>(z.re, z.im));
}
extern "C" BIONIC_CALL float bionic_cabsf(bionic_float_complex z) {
    return std::abs(std::complex<float>(z.re, z.im));
}
extern "C" BIONIC_CALL double bionic_carg(bionic_double_complex z) {
    return std::arg(std::complex<double>(z.re, z.im));
}
extern "C" BIONIC_CALL float bionic_cargf(bionic_float_complex z) {
    return std::arg(std::complex<float>(z.re, z.im));
}
extern "C" BIONIC_CALL double bionic_cimag(bionic_double_complex z) { return z.im; }
extern "C" BIONIC_CALL float bionic_cimagf(bionic_float_complex z) { return z.im; }
extern "C" BIONIC_CALL double bionic_creal(bionic_double_complex z) { return z.re; }
extern "C" BIONIC_CALL float bionic_crealf(bionic_float_complex z) { return z.re; }
extern "C" BIONIC_CALL bionic_double_complex bionic_conj(bionic_double_complex z) {
    return {z.re, -z.im};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_conjf(bionic_float_complex z) {
    return {z.re, -z.im};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_cproj(bionic_double_complex z) {
    if (std::isinf(z.re)) return {std::numeric_limits<double>::infinity(), std::copysign(0.0, z.im)};
    if (std::isinf(z.im)) return {0.0, z.im};
    return z;
}
extern "C" BIONIC_CALL bionic_float_complex bionic_cprojf(bionic_float_complex z) {
    if (std::isinf(z.re)) return {std::numeric_limits<float>::infinity(), std::copysign(0.0f, z.im)};
    if (std::isinf(z.im)) return {0.0f, z.im};
    return z;
}
extern "C" BIONIC_CALL bionic_double_complex bionic_csqrt(bionic_double_complex z) {
    const auto r = std::sqrt(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_csqrtf(bionic_float_complex z) {
    const auto r = std::sqrt(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_cexp(bionic_double_complex z) {
    const auto r = std::exp(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_cexpf(bionic_float_complex z) {
    const auto r = std::exp(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_clog(bionic_double_complex z) {
    const auto r = std::log(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_clogf(bionic_float_complex z) {
    const auto r = std::log(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_cpow(bionic_double_complex x, bionic_double_complex y) {
    const auto r = std::pow(std::complex<double>(x.re, x.im), std::complex<double>(y.re, y.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_cpowf(bionic_float_complex x, bionic_float_complex y) {
    const auto r = std::pow(std::complex<float>(x.re, x.im), std::complex<float>(y.re, y.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_csin(bionic_double_complex z) {
    const auto r = std::sin(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_csinf(bionic_float_complex z) {
    const auto r = std::sin(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_ccos(bionic_double_complex z) {
    const auto r = std::cos(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_ccosf(bionic_float_complex z) {
    const auto r = std::cos(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_ctan(bionic_double_complex z) {
    const auto r = std::tan(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_ctanf(bionic_float_complex z) {
    const auto r = std::tan(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_casin(bionic_double_complex z) {
    const auto r = std::asin(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_casinf(bionic_float_complex z) {
    const auto r = std::asin(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_cacos(bionic_double_complex z) {
    const auto r = std::acos(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_cacosf(bionic_float_complex z) {
    const auto r = std::acos(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_csinh(bionic_double_complex z) {
    const auto r = std::sinh(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_csinhf(bionic_float_complex z) {
    const auto r = std::sinh(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_ccosh(bionic_double_complex z) {
    const auto r = std::cosh(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_ccoshf(bionic_float_complex z) {
    const auto r = std::cosh(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_ctanh(bionic_double_complex z) {
    const auto r = std::tanh(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_ctanhf(bionic_float_complex z) {
    const auto r = std::tanh(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_catanh(bionic_double_complex z) {
    const auto r = std::atanh(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_catanhf(bionic_float_complex z) {
    const auto r = std::atanh(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_catan(bionic_double_complex z) {
    const auto r = std::atan(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_catanf(bionic_float_complex z) {
    const auto r = std::atan(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_double_complex bionic_cacosh(bionic_double_complex z) {
    const auto r = std::acosh(std::complex<double>(z.re, z.im));
    return {r.real(), r.imag()};
}
extern "C" BIONIC_CALL bionic_float_complex bionic_cacoshf(bionic_float_complex z) {
    const auto r = std::acosh(std::complex<float>(z.re, z.im));
    return {r.real(), r.imag()};
}

#if defined(_WIN32)
namespace {
double ld_to_double(bionic_long_double value) {
    unsigned __int128 bits = std::bit_cast<unsigned __int128>(value);
    const unsigned __int128 fraction = bits & ((static_cast<unsigned __int128>(1) << 112) - 1);
    const int field = static_cast<int>((bits >> 112) & 32767);
    const bool negative = ((bits >> 127) & 1) != 0;
    if (field == 32767) {
        if (fraction) return std::numeric_limits<double>::quiet_NaN();
        return negative ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();
    }
    if (field == 0 && fraction == 0) return negative ? -0.0 : 0.0;
    int exponent = 0;
    unsigned __int128 significand = fraction;
    if (field == 0) {
        exponent = 1 - 16383;
        while ((significand & (static_cast<unsigned __int128>(1) << 112)) == 0) { significand <<= 1; --exponent; }
    } else {
        exponent = field - 16383;
        significand |= (static_cast<unsigned __int128>(1) << 112);
    }
    uint64_t top = static_cast<uint64_t>(significand >> 60);
    const unsigned __int128 discarded = significand & ((static_cast<unsigned __int128>(1) << 60) - 1);
    const unsigned __int128 half = static_cast<unsigned __int128>(1) << 59;
    if (discarded > half || (discarded == half && (top & 1))) ++top;
    if (top >> 53) { top >>= 1; ++exponent; }
    const double mantissa = std::ldexp(static_cast<double>(top) / static_cast<double>(uint64_t{1} << 52), exponent);
    return negative ? -mantissa : mantissa;
}
bionic_long_double ld_from_double(double value) {
    if (std::isnan(value)) return std::bit_cast<bionic_long_double>((static_cast<unsigned __int128>(32767) << 112) | (static_cast<unsigned __int128>(1) << 111));
    if (std::isinf(value)) {
        unsigned __int128 bits = static_cast<unsigned __int128>(32767) << 112;
        if (std::signbit(value)) bits |= (static_cast<unsigned __int128>(1) << 127);
        return std::bit_cast<bionic_long_double>(bits);
    }
    if (value == 0.0) {
        unsigned __int128 bits = std::signbit(value) ? (static_cast<unsigned __int128>(1) << 127) : static_cast<unsigned __int128>(0);
        return std::bit_cast<bionic_long_double>(bits);
    }
    int exp = 0;
    const double frac = std::frexp(std::fabs(value), &exp);
    const uint64_t significand = static_cast<uint64_t>(std::ldexp(frac, 53));
    const unsigned __int128 fraction = (static_cast<unsigned __int128>(significand - (uint64_t{1} << 52))) << 60;
    unsigned __int128 bits = (static_cast<unsigned __int128>(static_cast<uint64_t>(exp - 1 + 16383)) << 112) | fraction;
    if (std::signbit(value)) bits |= (static_cast<unsigned __int128>(1) << 127);
    return std::bit_cast<bionic_long_double>(bits);
}
template <typename F>
bionic_long_double_complex apply_ld(bionic_long_double_complex z, F fn) {
    const std::complex<double> in(ld_to_double(z.re), ld_to_double(z.im));
    const std::complex<double> out = fn(in);
    return {ld_from_double(out.real()), ld_from_double(out.imag())};
}
} // namespace

extern "C" BIONIC_CALL bionic_long_double bionic_cabsl(bionic_long_double_complex z) {
    return ld_from_double(std::abs(std::complex<double>(ld_to_double(z.re), ld_to_double(z.im))));
}
extern "C" BIONIC_CALL bionic_long_double bionic_cargl(bionic_long_double_complex z) {
    return ld_from_double(std::arg(std::complex<double>(ld_to_double(z.re), ld_to_double(z.im))));
}
extern "C" BIONIC_CALL bionic_long_double bionic_cimagl(bionic_long_double_complex z) { return z.im; }
extern "C" BIONIC_CALL bionic_long_double bionic_creall(bionic_long_double_complex z) { return z.re; }
extern "C" BIONIC_CALL bionic_long_double_complex bionic_conjl(bionic_long_double_complex z) {
    unsigned __int128 bits = std::bit_cast<unsigned __int128>(z.im);
    bits ^= (static_cast<unsigned __int128>(1) << 127);
    return {z.re, std::bit_cast<bionic_long_double>(bits)};
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_cprojl(bionic_long_double_complex z) {
    const double re = ld_to_double(z.re);
    const double im = ld_to_double(z.im);
    if (std::isinf(re)) {
        unsigned __int128 bits = std::bit_cast<unsigned __int128>(z.im);
        bits &= ~(static_cast<unsigned __int128>(1) << 127);
        if (std::signbit(im)) bits |= (static_cast<unsigned __int128>(1) << 127);
        // copysign(0, im): zero with im's sign; magnitude bits zeroed below.
        bits &= (static_cast<unsigned __int128>(1) << 127);
        return {ld_from_double(std::numeric_limits<double>::infinity() * (std::signbit(re) ? -1 : 1)), std::bit_cast<bionic_long_double>(bits)};
    }
    if (std::isinf(im)) return {ld_from_double(0.0), z.im};
    return z;
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_csqrtl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::sqrt(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_cexpl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::exp(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_clogl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::log(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_cpowl(bionic_long_double_complex x, bionic_long_double_complex y) {
    const auto r = std::pow(std::complex<double>(ld_to_double(x.re), ld_to_double(x.im)),
                            std::complex<double>(ld_to_double(y.re), ld_to_double(y.im)));
    return {ld_from_double(r.real()), ld_from_double(r.imag())};
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_csinl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::sin(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_ccosl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::cos(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_ctanl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::tan(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_casinl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::asin(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_cacosl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::acos(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_csinhl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::sinh(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_ccoshl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::cosh(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_ctanhl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::tanh(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_catanhl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::atanh(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_catanl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::atan(v); });
}
extern "C" BIONIC_CALL bionic_long_double_complex bionic_cacoshl(bionic_long_double_complex z) {
    return apply_ld(z, [](std::complex<double> v) { return std::acosh(v); });
}
#endif
