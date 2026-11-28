#pragma once
#include "export.h"

#define FNM_NOMATCH 1
#define FNM_NOSYS 2
#define FNM_NOESCAPE 1
#define FNM_PATHNAME 2
#define FNM_PERIOD 4
#define FNM_LEADING_DIR 8
#define FNM_CASEFOLD 16
#define FNM_IGNORECASE FNM_CASEFOLD
#define FNM_FILE_NAME FNM_PATHNAME

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int fnmatch(const char* pattern, const char* text, int flags);
#ifdef __cplusplus
}
#endif
