#pragma once
/* WinAnd BSD err/warn family (guest ABI). */
#include <stddef.h>
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API __attribute__((noreturn)) void bionic_err(int status, const char* fmt, ...);
BIONIC_API __attribute__((noreturn)) void bionic_verr(int status, const char* fmt, const void* args);
BIONIC_API __attribute__((noreturn)) void bionic_errx(int status, const char* fmt, ...);
BIONIC_API __attribute__((noreturn)) void bionic_verrx(int status, const char* fmt, const void* args);
BIONIC_API void bionic_warn(const char* fmt, ...);
BIONIC_API void bionic_vwarn(const char* fmt, const void* args);
BIONIC_API void bionic_warnx(const char* fmt, ...);
BIONIC_API void bionic_vwarnx(const char* fmt, const void* args);
#ifdef __cplusplus
}
#endif
