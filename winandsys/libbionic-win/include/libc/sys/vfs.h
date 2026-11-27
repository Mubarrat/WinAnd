#pragma once

#include <stdint.h>
#include "export.h"

typedef struct { int __val[2]; } fsid_t;

#define BIONIC_STATFS_FIELDS \
    uint64_t f_type; \
    uint64_t f_bsize; \
    uint64_t f_blocks; \
    uint64_t f_bfree; \
    uint64_t f_bavail; \
    uint64_t f_files; \
    uint64_t f_ffree; \
    fsid_t f_fsid; \
    uint64_t f_namelen; \
    uint64_t f_frsize; \
    uint64_t f_flags; \
    uint64_t f_spare[4];

struct statfs { BIONIC_STATFS_FIELDS };
struct statfs64 { BIONIC_STATFS_FIELDS };
#undef BIONIC_STATFS_FIELDS

#define _STATFS_F_NAMELEN
#define _STATFS_F_FRSIZE
#define _STATFS_F_FLAGS

#define TMPFS_MAGIC 0x01021994
#define MSDOS_SUPER_MAGIC 0x4d44
#define EXFAT_SUPER_MAGIC 0x2011bab0
#define PIPEFS_MAGIC 0x50495045
#define PROC_SUPER_MAGIC 0x9fa0
#define SOCKFS_MAGIC 0x534f434b
#define ANON_INODE_FS_MAGIC 0x09041934
#define NTFS_SB_MAGIC 0x5346544e
#define UDF_SUPER_MAGIC 0x15013346

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int statfs(const char* path, struct statfs* result);
BIONIC_API int fstatfs(int fd, struct statfs* result);
BIONIC_API int statfs64(const char* path, struct statfs64* result);
BIONIC_API int fstatfs64(int fd, struct statfs64* result);

#ifdef __cplusplus
}
#endif
