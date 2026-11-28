#pragma once

#include <stdint.h>
#include "export.h"

#include "libc/time.h"

#define BIONIC_STAT_FIELDS \
    uint64_t st_dev; \
    uint64_t st_ino; \
    uint64_t st_nlink; \
    uint32_t st_mode; \
    uint32_t st_uid; \
    uint32_t st_gid; \
    uint32_t __pad0; \
    uint64_t st_rdev; \
    int64_t st_size; \
    int64_t st_blksize; \
    int64_t st_blocks; \
    struct bionic_timespec st_atim; \
    struct bionic_timespec st_mtim; \
    struct bionic_timespec st_ctim; \
    int64_t __pad3[3];

struct stat { BIONIC_STAT_FIELDS };
struct stat64 { BIONIC_STAT_FIELDS };
#undef BIONIC_STAT_FIELDS

#define S_IFMT 0170000
#define S_IFIFO 0010000
#define S_IFCHR 0020000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_IFLNK 0120000
#define S_IFSOCK 0140000
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#define S_ISCHR(mode) (((mode) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(mode) (((mode) & S_IFMT) == S_IFIFO)
#define S_ISLNK(mode) (((mode) & S_IFMT) == S_IFLNK)
#define S_ISSOCK(mode) (((mode) & S_IFMT) == S_IFSOCK)
#define UTIME_NOW ((1L << 30) - 1L)
#define UTIME_OMIT ((1L << 30) - 2L)

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int stat(const char* path, struct stat* result);
BIONIC_API int lstat(const char* path, struct stat* result);
BIONIC_API int fstat(int fd, struct stat* result);
BIONIC_API int fstatat(int dirfd, const char* path, struct stat* result, int flags);
BIONIC_API int stat64(const char* path, struct stat64* result);
BIONIC_API int lstat64(const char* path, struct stat64* result);
BIONIC_API int fstat64(int fd, struct stat64* result);
BIONIC_API int fstatat64(int dirfd, const char* path, struct stat64* result, int flags);
BIONIC_API int mkdir(const char* path, uint32_t mode);
BIONIC_API int mkdirat(int dirfd, const char* path, uint32_t mode);
BIONIC_API int chmod(const char* path, uint32_t mode);
BIONIC_API int fchmod(int fd, uint32_t mode);
BIONIC_API int fchmodat(int dirfd, const char* path, uint32_t mode, int flags);
BIONIC_API int utimensat(int dirfd, const char* path, const struct bionic_timespec times[2], int flags);
BIONIC_API int futimens(int fd, const struct bionic_timespec times[2]);

#ifdef __cplusplus
}
#endif
