#pragma once

#include "libc/sys/stat.h"

#define FTW_F 0
#define FTW_D 1
#define FTW_DNR 2
#define FTW_DP 3
#define FTW_NS 4
#define FTW_SL 5
#define FTW_SLN 6
#define FTW_PHYS 1
#define FTW_MOUNT 2
#define FTW_DEPTH 4
#define FTW_CHDIR 8

struct FTW { int base; int level; };

#ifdef __cplusplus
extern "C" {
#endif
typedef int (BIONIC_CALL *bionic_nftw_callback)(const char*, const struct stat*, int, struct FTW*);
typedef int (BIONIC_CALL *bionic_ftw_callback)(const char*, const struct stat*, int);
BIONIC_API int nftw(const char* path, bionic_nftw_callback callback, int max_fds, int flags);
BIONIC_API int ftw(const char* path, bionic_ftw_callback callback, int max_fds);
#ifdef __cplusplus
}
#endif
