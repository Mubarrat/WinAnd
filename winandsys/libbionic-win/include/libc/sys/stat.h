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

struct statx_timestamp {
    int64_t tv_sec;
    uint32_t tv_nsec;
    int32_t reserved;
};

struct statx {
    uint32_t stx_mask, stx_blksize;
    uint64_t stx_attributes;
    uint32_t stx_nlink, stx_uid, stx_gid;
    uint16_t stx_mode, __spare0[1];
    uint64_t stx_ino, stx_size, stx_blocks, stx_attributes_mask;
    struct statx_timestamp stx_atime, stx_btime, stx_ctime, stx_mtime;
    uint32_t stx_rdev_major, stx_rdev_minor, stx_dev_major, stx_dev_minor;
    uint64_t stx_mnt_id;
    uint32_t stx_dio_mem_align, stx_dio_offset_align;
    uint64_t stx_subvol;
    uint32_t stx_atomic_write_unit_min, stx_atomic_write_unit_max, stx_atomic_write_segments_max;
    uint32_t stx_dio_read_offset_align, stx_atomic_write_unit_max_opt, __spare2[1];
    uint64_t __spare3[8];
};

#define STATX_TYPE 0x0001U
#define STATX_MODE 0x0002U
#define STATX_NLINK 0x0004U
#define STATX_UID 0x0008U
#define STATX_GID 0x0010U
#define STATX_ATIME 0x0020U
#define STATX_MTIME 0x0040U
#define STATX_CTIME 0x0080U
#define STATX_INO 0x0100U
#define STATX_SIZE 0x0200U
#define STATX_BLOCKS 0x0400U
#define STATX_BASIC_STATS 0x07ffU
#define STATX_BTIME 0x0800U
#define STATX__RESERVED 0x80000000U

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
BIONIC_API int statx(int dirfd, const char* path, int flags, unsigned mask, struct statx* result);
BIONIC_API int stat64(const char* path, struct stat64* result);
BIONIC_API int lstat64(const char* path, struct stat64* result);
BIONIC_API int fstat64(int fd, struct stat64* result);
BIONIC_API int fstatat64(int dirfd, const char* path, struct stat64* result, int flags);
BIONIC_API int mkdir(const char* path, uint32_t mode);
BIONIC_API int mkdirat(int dirfd, const char* path, uint32_t mode);
BIONIC_API int bionic_mkfifo(const char* path, uint32_t mode);
BIONIC_API int mknod(const char* path, uint32_t mode, uint64_t device);
BIONIC_API int mknodat(int dirfd, const char* path, uint32_t mode, uint64_t device);
BIONIC_API uint32_t umask(uint32_t mode);
BIONIC_API int chmod(const char* path, uint32_t mode);
BIONIC_API int fchmod(int fd, uint32_t mode);
BIONIC_API int fchmodat(int dirfd, const char* path, uint32_t mode, int flags);
BIONIC_API int utimensat(int dirfd, const char* path, const struct bionic_timespec times[2], int flags);
BIONIC_API int futimens(int fd, const struct bionic_timespec times[2]);

#ifdef __cplusplus
}
#endif

#define mkfifo bionic_mkfifo
