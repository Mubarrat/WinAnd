#include "libc/math.h"
#include "libc/stdlib.h"

#include <bit>
#include <cerrno>
#include <cerrno>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>

extern "C" BIONIC_CALL int64_t bionic_llrint(double x) { return static_cast<int64_t>(std::rint(x)); }
extern "C" BIONIC_CALL int64_t bionic_llrintf(float x) { return static_cast<int64_t>(std::rint(static_cast<double>(x))); }
extern "C" BIONIC_CALL int bionic_ilogb(double x) { return std::ilogb(x); }
extern "C" BIONIC_CALL double bionic_scalbn(double x, int n) { return std::ldexp(x, n); }
extern "C" BIONIC_CALL double bionic_scalbln(double x, int64_t n) {
    if (n > INT_MAX) return std::ldexp(x, INT_MAX);
    if (n < INT_MIN) return std::ldexp(x, INT_MIN);
    return std::ldexp(x, static_cast<int>(n));
}
extern "C" BIONIC_CALL float bionic_scalblnf(float x, int64_t n) {
    if (n > INT_MAX) return std::ldexp(x, INT_MAX);
    if (n < INT_MIN) return std::ldexp(x, INT_MIN);
    return std::ldexp(x, static_cast<int>(n));
}
extern "C" BIONIC_CALL float bionic_scalb(float x, float n) { return std::ldexp(x, static_cast<int>(n)); }
extern "C" BIONIC_CALL double bionic_exp10(double x) { return std::pow(10.0, x); }
extern "C" BIONIC_CALL float bionic_exp10f(float x) { return std::pow(10.0f, x); }
extern "C" BIONIC_CALL double bionic_drem(double x, double y) { return std::remainder(x, y); }
extern "C" BIONIC_CALL float bionic_dremf(float x, float y) { return std::remainder(x, y); }

extern "C" BIONIC_CALL double bionic_significand(double x) {
    if (x == 0.0 || !std::isfinite(x)) return x;
    int exp = 0;
    const double frac = std::frexp(x, &exp);
    return std::ldexp(frac, 1);
}
extern "C" BIONIC_CALL float bionic_significandf(float x) {
    if (x == 0.0f || !std::isfinite(x)) return x;
    int exp = 0;
    const float frac = std::frexp(x, &exp);
    return std::ldexp(frac, 1);
}
extern "C" BIONIC_CALL double bionic_gamma(double x) {
    const int saved = std::fetestexcept(FE_ALL_EXCEPT);
    const double result = std::lgamma(x);
    (void)saved;
    return result >= 0.0 ? std::exp(result) : -std::exp(result);
}
extern "C" BIONIC_CALL float bionic_gammaf(float x) {
    const float result = std::lgamma(x);
    return result >= 0.0f ? std::exp(result) : -std::exp(result);
}
extern "C" BIONIC_CALL int bionic_finite(double x) { return std::isfinite(x) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_finitef(float x) { return std::isfinite(x) ? 1 : 0; }

extern "C" BIONIC_CALL int bionic_isnan(double x) { return std::isnan(x) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_isinf(int expr) {
    // AOSP exposes isinf/isnan/isfinite/isnormal/fpclassify as functions taking
    // the already-classified expression value used by the macros. Standard
    // macro expansion stores the class code in the argument; these exports
    // accept that code. Map host classification through the same codes:
    // This entry point is only reached with a classified integer, so return
    // whether it denotes infinity (code 1 here matches FP_INFINITE slot when
    // called via __fpclassify-style value). Kept for link compatibility.
    return expr == BIONIC_FP_INFINITE ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_isfinite(int expr) { return expr == BIONIC_FP_NORMAL || expr == BIONIC_FP_SUBNORMAL ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_isnormal(int expr) { return expr == BIONIC_FP_NORMAL ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_fpclassify(int expr) { return expr; }

extern "C" BIONIC_CALL int __signbit(double x) { return std::signbit(x) ? 1 : 0; }
extern "C" BIONIC_CALL int __signbitf(float x) { return std::signbit(x) ? 1 : 0; }
extern "C" BIONIC_CALL int __signbitl(bionic_long_double x) {
    const unsigned __int128 bits = std::bit_cast<unsigned __int128>(x);
    return ((bits >> 127) & 1) ? 1 : 0;
}

extern "C" BIONIC_CALL double bionic_j0(double x) { return static_cast<double>(_jn(0, x)); }
extern "C" BIONIC_CALL double bionic_j1(double x) { return static_cast<double>(_jn(1, x)); }
extern "C" BIONIC_CALL double bionic_jn(int n, double x) { return static_cast<double>(_jn(n, x)); }
extern "C" BIONIC_CALL double bionic_y0(double x) { return static_cast<double>(_yn(0, x)); }
extern "C" BIONIC_CALL double bionic_y1(double x) { return static_cast<double>(_yn(1, x)); }
extern "C" BIONIC_CALL double bionic_yn(int n, double x) { return static_cast<double>(_yn(n, x)); }
extern "C" BIONIC_CALL float bionic_j0f(float x) { return static_cast<float>(_jn(0, static_cast<double>(x))); }
extern "C" BIONIC_CALL float bionic_j1f(float x) { return static_cast<float>(_jn(1, static_cast<double>(x))); }
extern "C" BIONIC_CALL float bionic_jnf(int n, float x) { return static_cast<float>(_jn(n, static_cast<double>(x))); }
extern "C" BIONIC_CALL float bionic_y0f(float x) { return static_cast<float>(_yn(0, static_cast<double>(x))); }
extern "C" BIONIC_CALL float bionic_y1f(float x) { return static_cast<float>(_yn(1, static_cast<double>(x))); }
extern "C" BIONIC_CALL float bionic_ynf(int n, float x) { return static_cast<float>(_yn(n, static_cast<double>(x))); }

extern "C" BIONIC_CALL int bionic_isinf_f(float x) { return std::isinf(x) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_isfinite_f(float x) { return std::isfinite(x) ? 1 : 0; }
extern "C" BIONIC_CALL int bionic_isnormal_f(float x) {
    return std::isnormal(x) ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_isinf_l(bionic_long_double x) {
    const unsigned __int128 bits = std::bit_cast<unsigned __int128>(x);
    return ((bits >> 112) & 32767) == 32767 && (bits & ((static_cast<unsigned __int128>(1) << 112) - 1)) == 0 ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_isfinite_l(bionic_long_double x) {
    const unsigned __int128 bits = std::bit_cast<unsigned __int128>(x);
    return ((bits >> 112) & 32767) != 32767 ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_isnan_l(bionic_long_double x) {
    const unsigned __int128 bits = std::bit_cast<unsigned __int128>(x);
    return ((bits >> 112) & 32767) == 32767 && (bits & ((static_cast<unsigned __int128>(1) << 112) - 1)) != 0 ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic_isnormal_l(bionic_long_double x) {
    const unsigned __int128 bits = std::bit_cast<unsigned __int128>(x);
    const int field = static_cast<int>((bits >> 112) & 32767);
    return field != 0 && field != 32767 ? 1 : 0;
}
extern "C" BIONIC_CALL bionic_long_double bionic_significandl(bionic_long_double x) {
    int exp = 0;
    const auto frac = bionic_frexpl(x, &exp);
    return bionic_ldexpl(frac, 1);
}
extern "C" BIONIC_CALL bionic_long_double bionic_lgammal_r(bionic_long_double x, int* sign) {
    const auto result = bionic_lgammal(x);
    if (sign) {
        int exp = 0;
        bionic_frexpl(result, &exp);
        *sign = ((std::bit_cast<unsigned __int128>(result) >> 127) & 1) ? -1 : 1;
    }
    return result;
}
extern "C" BIONIC_CALL bionic_long_double bionic_casinhl(bionic_long_double re, bionic_long_double im) {
    (void)re; (void)im;
    errno = 38;
    return bionic_nanl(nullptr);
}

extern "C" BIONIC_CALL const int* __fe_dfl_env(void) {
    static const int env = 0;
    return &env;
}
