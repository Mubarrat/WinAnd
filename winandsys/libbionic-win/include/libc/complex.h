#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/math.h"

typedef struct { double re; double im; } bionic_double_complex;
typedef struct { float re; float im; } bionic_float_complex;
#if defined(_WIN32)
typedef struct { bionic_long_double re; bionic_long_double im; } bionic_long_double_complex;
#endif

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API double bionic_cabs(bionic_double_complex z);
BIONIC_API float bionic_cabsf(bionic_float_complex z);
BIONIC_API double bionic_carg(bionic_double_complex z);
BIONIC_API float bionic_cargf(bionic_float_complex z);
BIONIC_API double bionic_cimag(bionic_double_complex z);
BIONIC_API float bionic_cimagf(bionic_float_complex z);
BIONIC_API double bionic_creal(bionic_double_complex z);
BIONIC_API float bionic_crealf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_conj(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_conjf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_cproj(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_cprojf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_csqrt(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_csqrtf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_cexp(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_cexpf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_clog(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_clogf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_cpow(bionic_double_complex x, bionic_double_complex y);
BIONIC_API bionic_float_complex bionic_cpowf(bionic_float_complex x, bionic_float_complex y);
BIONIC_API bionic_double_complex bionic_csin(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_csinf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_ccos(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_ccosf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_ctan(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_ctanf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_casin(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_casinf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_cacos(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_cacosf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_csinh(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_csinhf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_ccosh(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_ccoshf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_ctanh(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_ctanhf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_catanh(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_catanhf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_catan(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_catanf(bionic_float_complex z);
BIONIC_API bionic_double_complex bionic_cacosh(bionic_double_complex z);
BIONIC_API bionic_float_complex bionic_cacoshf(bionic_float_complex z);

#if defined(_WIN32)
BIONIC_API bionic_long_double bionic_cabsl(bionic_long_double_complex z);
BIONIC_API bionic_long_double bionic_cargl(bionic_long_double_complex z);
BIONIC_API bionic_long_double bionic_cimagl(bionic_long_double_complex z);
BIONIC_API bionic_long_double bionic_creall(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_conjl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_cprojl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_csqrtl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_cexpl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_clogl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_cpowl(bionic_long_double_complex x, bionic_long_double_complex y);
BIONIC_API bionic_long_double_complex bionic_csinl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_ccosl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_ctanl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_casinl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_cacosl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_csinhl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_ccoshl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_ctanhl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_catanhl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_catanl(bionic_long_double_complex z);
BIONIC_API bionic_long_double_complex bionic_cacoshl(bionic_long_double_complex z);
#endif

#ifdef __cplusplus
}
#endif
