#include "export.h"
#include "libc/math.h"

#include <cmath>
#include <cstdint>

extern "C" BIONIC_CALL double bionic_frexp(double value, int* exponent) {
    return std::frexp(value, exponent);
}

extern "C" BIONIC_CALL float bionic_frexpf(float value, int* exponent) {
    return std::frexp(value, exponent);
}

extern "C" BIONIC_CALL double bionic_modf(double value, double* integral) {
    return std::modf(value, integral);
}

extern "C" BIONIC_CALL float bionic_modff(float value, float* integral) {
    return std::modf(value, integral);
}

// The guest calls with the x86-64 SysV ABI. The UCRT calls use the host ABI.
#define MATH_UNARY(name) \
    extern "C" BIONIC_CALL double bionic_##name(double value) { return std::name(value); } \
    extern "C" BIONIC_CALL float bionic_##name##f(float value) { return std::name(value); }

#define MATH_BINARY(name) \
    extern "C" BIONIC_CALL double bionic_##name(double x, double y) { return std::name(x, y); } \
    extern "C" BIONIC_CALL float bionic_##name##f(float x, float y) { return std::name(x, y); }

MATH_UNARY(acos)
MATH_UNARY(acosh)
MATH_UNARY(asin)
MATH_UNARY(asinh)
MATH_UNARY(atan)
MATH_UNARY(atanh)
MATH_UNARY(cbrt)
MATH_UNARY(ceil)
MATH_UNARY(cos)
MATH_UNARY(cosh)
MATH_UNARY(erf)
MATH_UNARY(erfc)
MATH_UNARY(exp)
MATH_UNARY(exp2)
MATH_UNARY(expm1)
MATH_UNARY(fabs)
MATH_UNARY(floor)
MATH_UNARY(lgamma)
MATH_UNARY(log)
MATH_UNARY(log10)
MATH_UNARY(log1p)
MATH_UNARY(log2)
MATH_UNARY(logb)
MATH_UNARY(nearbyint)
MATH_UNARY(rint)
MATH_UNARY(round)
MATH_UNARY(sin)
MATH_UNARY(sinh)
MATH_UNARY(sqrt)
MATH_UNARY(tan)
MATH_UNARY(tanh)
MATH_UNARY(tgamma)
MATH_UNARY(trunc)

MATH_BINARY(atan2)
MATH_BINARY(copysign)
MATH_BINARY(fdim)
MATH_BINARY(fmax)
MATH_BINARY(fmin)
MATH_BINARY(fmod)
MATH_BINARY(hypot)
MATH_BINARY(nextafter)
MATH_BINARY(pow)
MATH_BINARY(remainder)

extern "C" BIONIC_CALL double bionic_fma(double x, double y, double z) {
    return std::fma(x, y, z);
}

extern "C" BIONIC_CALL float bionic_fmaf(float x, float y, float z) {
    return std::fma(x, y, z);
}

extern "C" BIONIC_CALL void bionic_sincos(double x, double* sinp, double* cosp) {
    if (sinp) *sinp = std::sin(x);
    if (cosp) *cosp = std::cos(x);
}

extern "C" BIONIC_CALL void bionic_sincosf(float x, float* sinp, float* cosp) {
    if (sinp) *sinp = std::sin(x);
    if (cosp) *cosp = std::cos(x);
}

#define MATH_LONG_UNARY(name) \
    extern "C" BIONIC_CALL int64_t bionic_##name(double x) { return static_cast<int64_t>(std::l##name(x)); } \
    extern "C" BIONIC_CALL int64_t bionic_##name##f(float x) { return static_cast<int64_t>(std::l##name(x)); }
MATH_LONG_UNARY(lround)
MATH_LONG_UNARY(lrint)

// Android x86-64 uses 64-bit long and long long.
extern "C" BIONIC_CALL int64_t bionic_llround(double x) { return std::llround(x); }
extern "C" BIONIC_CALL int64_t bionic_llroundf(float x) { return std::llround(x); }
extern "C" BIONIC_CALL int bionic_ilogbf(float x) { return std::ilogb(x); }
extern "C" BIONIC_CALL int bionic_isnanf(float x) { return std::isnan(x); }
extern "C" BIONIC_CALL double bionic_ldexp(double x, int n) { return std::ldexp(x, n); }
extern "C" BIONIC_CALL float bionic_ldexpf(float x, int n) { return std::ldexp(x, n); }
extern "C" BIONIC_CALL float bionic_scalbnf(float x, int n) { return std::ldexp(x, n); }
extern "C" BIONIC_CALL double bionic_nan(const char* tag) { return std::nan(tag); }
extern "C" BIONIC_CALL float bionic_nanf(const char* tag) { return std::nanf(tag); }
