#pragma once
/* WinAnd execinfo: backtrace capture for guest code. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_backtrace(void** buffer, int size);
BIONIC_API char** bionic_backtrace_symbols(void* const* buffer, int size);
BIONIC_API void bionic_backtrace_symbols_fd(void* const* buffer, int size, int fd);
#ifdef __cplusplus
}
#endif
