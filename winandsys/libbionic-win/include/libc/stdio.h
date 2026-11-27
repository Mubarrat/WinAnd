#pragma once

#include <stdio.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Win32 callers use this spelling to avoid the UCRT's rename import. */
BIONIC_API int bionic_rename(const char* old_path, const char* new_path);
BIONIC_API int renameat(int old_dirfd, const char* old_path, int new_dirfd, const char* new_path);

#ifdef __cplusplus
}
#endif
