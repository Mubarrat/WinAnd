#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#if defined(_WIN32)
typedef unsigned char bionic_long_double __attribute__((vector_size(16)));
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Double and float */
BIONIC_API double bionic_acos(double x);
BIONIC_API double bionic_acosh(double x);
BIONIC_API double bionic_asin(double x);
BIONIC_API double bionic_asinh(double x);
BIONIC_API double bionic_atan(double x);
BIONIC_API double bionic_atan2(double y, double x);
BIONIC_API double bionic_atanh(double x);
BIONIC_API double bionic_cbrt(double x);
BIONIC_API double bionic_ceil(double x);
BIONIC_API double bionic_cos(double x);
BIONIC_API double bionic_cosh(double x);
BIONIC_API double bionic_erf(double x);
BIONIC_API double bionic_erfc(double x);
BIONIC_API double bionic_exp(double x);
BIONIC_API double bionic_exp2(double x);
BIONIC_API double bionic_expm1(double x);
BIONIC_API double bionic_fabs(double x);
BIONIC_API double bionic_floor(double x);
BIONIC_API double bionic_fmod(double x, double y);
BIONIC_API double bionic_fma(double x, double y, double z);
BIONIC_API double bionic_lgamma(double x);
BIONIC_API double bionic_log(double x);
BIONIC_API double bionic_log10(double x);
BIONIC_API double bionic_log1p(double x);
BIONIC_API double bionic_log2(double x);
BIONIC_API double bionic_logb(double x);
BIONIC_API double bionic_nearbyint(double x);
BIONIC_API double bionic_rint(double x);
BIONIC_API double bionic_round(double x);
BIONIC_API double bionic_sin(double x);
BIONIC_API double bionic_sinh(double x);
BIONIC_API double bionic_sqrt(double x);
BIONIC_API double bionic_tan(double x);
BIONIC_API double bionic_tanh(double x);
BIONIC_API double bionic_tgamma(double x);
BIONIC_API double bionic_trunc(double x);
BIONIC_API double bionic_pow(double x, double y);
BIONIC_API double bionic_hypot(double x, double y);
BIONIC_API double bionic_copysign(double x, double y);
BIONIC_API double bionic_fdim(double x, double y);
BIONIC_API double bionic_fmax(double x, double y);
BIONIC_API double bionic_fmin(double x, double y);
BIONIC_API double bionic_nextafter(double x, double y);
BIONIC_API double bionic_remainder(double x, double y);
BIONIC_API double bionic_frexp(double x, int* exponent);
BIONIC_API double bionic_modf(double x, double* integral);
BIONIC_API double bionic_ldexp(double x, int exponent);
BIONIC_API double bionic_nan(const char* tag);
BIONIC_API int bionic_ilogb(double x);
BIONIC_API int64_t bionic_llround(double x);
BIONIC_API int64_t bionic_lround(double x);
BIONIC_API int64_t bionic_llrint(double x);
BIONIC_API int64_t bionic_lrint(double x);
BIONIC_API double bionic_scalbn(double x, int n);
BIONIC_API double bionic_scalbln(double x, int64_t n);
BIONIC_API void bionic_sincos(double x, double* sinp, double* cosp);
BIONIC_API double bionic_exp10(double x);
BIONIC_API double bionic_drem(double x, double y);
BIONIC_API double bionic_significand(double x);
BIONIC_API double bionic_gamma(double x);
BIONIC_API int bionic_finite(double x);
BIONIC_API int bionic_isnan(double x);
BIONIC_API int bionic_isinf(int expr);
BIONIC_API int bionic_isfinite(int expr);
BIONIC_API int bionic_isnormal(int expr);
BIONIC_API int bionic_fpclassify(int expr);
BIONIC_API int __signbit(double x);
BIONIC_API double bionic_j0(double x);
BIONIC_API double bionic_j1(double x);
BIONIC_API double bionic_jn(int n, double x);
BIONIC_API double bionic_y0(double x);
BIONIC_API double bionic_y1(double x);
BIONIC_API double bionic_yn(int n, double x);
BIONIC_API const int* __fe_dfl_env(void);

BIONIC_API float bionic_acosf(float x);
BIONIC_API float bionic_acoshf(float x);
BIONIC_API float bionic_asinf(float x);
BIONIC_API float bionic_asinhf(float x);
BIONIC_API float bionic_atanf(float x);
BIONIC_API float bionic_atan2f(float y, float x);
BIONIC_API float bionic_atanhf(float x);
BIONIC_API float bionic_cbrtf(float x);
BIONIC_API float bionic_ceilf(float x);
BIONIC_API float bionic_cosf(float x);
BIONIC_API float bionic_coshf(float x);
BIONIC_API float bionic_erff(float x);
BIONIC_API float bionic_erfcf(float x);
BIONIC_API float bionic_expf(float x);
BIONIC_API float bionic_exp2f(float x);
BIONIC_API float bionic_expm1f(float x);
BIONIC_API float bionic_fabsf(float x);
BIONIC_API float bionic_floorf(float x);
BIONIC_API float bionic_fmodf(float x, float y);
BIONIC_API float bionic_fmaf(float x, float y, float z);
BIONIC_API float bionic_lgammaf(float x);
BIONIC_API float bionic_logf(float x);
BIONIC_API float bionic_log10f(float x);
BIONIC_API float bionic_log1pf(float x);
BIONIC_API float bionic_log2f(float x);
BIONIC_API float bionic_logbf(float x);
BIONIC_API float bionic_nearbyintf(float x);
BIONIC_API float bionic_rintf(float x);
BIONIC_API float bionic_roundf(float x);
BIONIC_API float bionic_sinf(float x);
BIONIC_API float bionic_sinhf(float x);
BIONIC_API float bionic_sqrtf(float x);
BIONIC_API float bionic_tanf(float x);
BIONIC_API float bionic_tanhf(float x);
BIONIC_API float bionic_tgammaf(float x);
BIONIC_API float bionic_truncf(float x);
BIONIC_API float bionic_powf(float x, float y);
BIONIC_API float bionic_hypotf(float x, float y);
BIONIC_API float bionic_copysignf(float x, float y);
BIONIC_API float bionic_fdimf(float x, float y);
BIONIC_API float bionic_fmaxf(float x, float y);
BIONIC_API float bionic_fminf(float x, float y);
BIONIC_API float bionic_nextafterf(float x, float y);
BIONIC_API float bionic_remainderf(float x, float y);
BIONIC_API float bionic_frexpf(float x, int* exponent);
BIONIC_API float bionic_modff(float x, float* integral);
BIONIC_API float bionic_ldexpf(float x, int exponent);
BIONIC_API float bionic_nanf(const char* tag);
BIONIC_API int bionic_ilogbf(float x);
BIONIC_API int64_t bionic_llroundf(float x);
BIONIC_API int64_t bionic_lroundf(float x);
BIONIC_API int64_t bionic_llrintf(float x);
BIONIC_API int64_t bionic_lrintf(float x);
BIONIC_API float bionic_scalbnf(float x, int n);
BIONIC_API float bionic_scalblnf(float x, int64_t n);
BIONIC_API void bionic_sincosf(float x, float* sinp, float* cosp);
BIONIC_API float bionic_exp10f(float x);
BIONIC_API float bionic_dremf(float x, float y);
BIONIC_API float bionic_significandf(float x);
BIONIC_API float bionic_gammaf(float x);
BIONIC_API int bionic_finitef(float x);
BIONIC_API int __signbitf(float x);
BIONIC_API float bionic_j0f(float x);
BIONIC_API float bionic_j1f(float x);
BIONIC_API float bionic_jnf(int n, float x);
BIONIC_API float bionic_y0f(float x);
BIONIC_API float bionic_y1f(float x);
BIONIC_API float bionic_ynf(int n, float x);
BIONIC_API float bionic_scalb(float x, float n);

/* FP classification kinds (AOSP math.h values). */
#define BIONIC_FP_NAN 0
#define BIONIC_FP_INFINITE 1
#define BIONIC_FP_ZERO 2
#define BIONIC_FP_SUBNORMAL 3
#define BIONIC_FP_NORMAL 4

/* Long double (binary128 on Android x86-64). */
#if defined(_WIN32)
BIONIC_API bionic_long_double bionic_acosl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_asinl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_atanl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_atan2l(bionic_long_double y, bionic_long_double x);
BIONIC_API bionic_long_double bionic_cosl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_sinl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_tanl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_acoshl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_asinhl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_atanhl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_coshl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_sinhl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_tanhl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_expl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_exp2l(bionic_long_double x);
BIONIC_API bionic_long_double bionic_expm1l(bionic_long_double x);
BIONIC_API bionic_long_double bionic_logl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_log2l(bionic_long_double x);
BIONIC_API bionic_long_double bionic_log10l(bionic_long_double x);
BIONIC_API bionic_long_double bionic_log1pl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_logbl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_powl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_sqrtl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_cbrtl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_hypotl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_ceill(bionic_long_double x);
BIONIC_API bionic_long_double bionic_floorl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_truncl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_roundl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_rintl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_nearbyintl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_fabsl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_copysignl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_fdiml(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_fmal(bionic_long_double x, bionic_long_double y, bionic_long_double z);
BIONIC_API bionic_long_double bionic_fmaxl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_fminl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_fmodl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_remainderl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_nextafterl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_nexttowardl(bionic_long_double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_nexttowardf(double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_nexttoward(double x, bionic_long_double y);
BIONIC_API bionic_long_double bionic_scalbnl(bionic_long_double x, int n);
BIONIC_API bionic_long_double bionic_scalblnl(bionic_long_double x, int64_t n);
BIONIC_API bionic_long_double bionic_nanl(const char* tag);
BIONIC_API bionic_long_double bionic_modfl(bionic_long_double x, bionic_long_double* integral);
BIONIC_API bionic_long_double bionic_lgammal(bionic_long_double x);
BIONIC_API bionic_long_double bionic_tgammal(bionic_long_double x);
BIONIC_API bionic_long_double bionic_erfl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_erfcl(bionic_long_double x);
BIONIC_API void bionic_sincosl(bionic_long_double x, bionic_long_double* sinp, bionic_long_double* cosp);
BIONIC_API int bionic_ilogbl(bionic_long_double x);
BIONIC_API int64_t bionic_llrintl(bionic_long_double x);
BIONIC_API int64_t bionic_llroundl(bionic_long_double x);
BIONIC_API int64_t bionic_lrintl(bionic_long_double x);
BIONIC_API int64_t bionic_lroundl(bionic_long_double x);
BIONIC_API bionic_long_double bionic_scalbl(bionic_long_double x, bionic_long_double n);
#endif

#ifdef __cplusplus
}
#endif
