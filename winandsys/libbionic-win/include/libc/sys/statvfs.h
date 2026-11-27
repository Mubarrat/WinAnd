#pragma once

#include <stdint.h>
#include "export.h"

#define BIONIC_STATVFS_FIELDS \
    uint64_t f_bsize; \
    uint64_t f_frsize; \
    uint64_t f_blocks; \
    uint64_t f_bfree; \
    uint64_t f_bavail; \
    uint64_t f_files; \
    uint64_t f_ffree; \
    uint64_t f_favail; \
    uint64_t f_fsid; \
    uint64_t f_flag; \
    uint64_t f_namemax; \
    uint32_t __f_reserved[6];

struct statvfs { BIONIC_STATVFS_FIELDS };
struct statvfs64 { BIONIC_STATVFS_FIELDS };
#undef BIONIC_STATVFS_FIELDS

#define ST_RDONLY 0x0001
#define ST_NOSUID 0x0002
#define ST_NODEV 0x0004
#define ST_NOEXEC 0x0008
#define ST_SYNCHRONOUS 0x0010
#define ST_MANDLOCK 0x0040
#define ST_NOATIME 0x0400
#define ST_NODIRATIME 0x0800
#define ST_RELATIME 0x1000
#define ST_NOSYMFOLLOW 0x2000

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int statvfs(const char* path, struct statvfs* result);
BIONIC_API int fstatvfs(int fd, struct statvfs* result);
BIONIC_API int statvfs64(const char* path, struct statvfs64* result);
BIONIC_API int fstatvfs64(int fd, struct statvfs64* result);

#ifdef __cplusplus
}
#endif
