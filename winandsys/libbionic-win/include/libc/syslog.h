#pragma once

#include "export.h"

#define LOG_PID 0x01
#define LOG_PERROR 0x20
#define LOG_USER (1 << 3)
#define LOG_MASK(priority) (1 << (priority))

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API void openlog(const char* ident, int options, int facility);
BIONIC_API void closelog(void);
BIONIC_API int setlogmask(int mask);

#ifdef __cplusplus
}
#endif
