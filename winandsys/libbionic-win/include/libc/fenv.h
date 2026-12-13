#pragma once

#include <stdint.h>
#include "export.h"

typedef struct { uint32_t __env[4]; } bionic_fenv_t;
typedef struct { uint32_t __env[4]; } bionic_fexcept_t;

#define BIONIC_FE_DIVBYZERO 0x04
#define BIONIC_FE_INEXACT 0x20
#define BIONIC_FE_INVALID 0x01
#define BIONIC_FE_OVERFLOW 0x08
#define BIONIC_FE_UNDERFLOW 0x10
#define BIONIC_FE_ALL_EXCEPT (BIONIC_FE_DIVBYZERO | BIONIC_FE_INEXACT | BIONIC_FE_INVALID | BIONIC_FE_OVERFLOW | BIONIC_FE_UNDERFLOW)
#define BIONIC_FE_TONEAREST 0x0000
#define BIONIC_FE_TOWARDZERO 0x0c00
#define BIONIC_FE_UPWARD 0x0800
#define BIONIC_FE_DOWNWARD 0x0400
#define BIONIC_FE_DOWNWARD_ 0x0400

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int bionic_feclearexcept(int excepts);
BIONIC_API int bionic_fegetexceptflag(bionic_fexcept_t* flag, int excepts);
BIONIC_API int bionic_fesetexceptflag(const bionic_fexcept_t* flag, int excepts);
BIONIC_API int bionic_feraiseexcept(int excepts);
BIONIC_API int bionic_fetestexcept(int excepts);
BIONIC_API int bionic_fegetround(void);
BIONIC_API int bionic_fesetround(int rounding);
BIONIC_API int bionic_fegetenv(bionic_fenv_t* env);
BIONIC_API int bionic_fesetenv(const bionic_fenv_t* env);
BIONIC_API int bionic_feholdexcept(bionic_fenv_t* env);
BIONIC_API int bionic_feupdateenv(const bionic_fenv_t* env);
BIONIC_API int bionic_feenableexcept(int excepts);
BIONIC_API int bionic_fedisableexcept(int excepts);
BIONIC_API int bionic_fegetexcept(void);

#ifdef __cplusplus
}
#endif
