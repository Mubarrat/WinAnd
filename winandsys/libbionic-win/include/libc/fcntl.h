#pragma once

#include <stdint.h>

#include "export.h"

#define O_RDONLY 00000000
#define O_WRONLY 00000001
#define O_RDWR 00000002
#define O_ACCMODE 00000003
#define O_CREAT 00000100
#define O_EXCL 00000200
#define O_TRUNC 00001000
#define O_APPEND 00002000
#define O_NONBLOCK 00004000
#define O_LARGEFILE 00100000
#define O_DIRECTORY 00200000
#define O_NOFOLLOW 00400000
#define O_CLOEXEC 02000000
#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200
#define AT_EACCESS 0x200
#define AT_SYMLINK_FOLLOW 0x400
#define AT_EMPTY_PATH 0x1000
#define F_DUPFD 0
#define F_GETFD 1
#define F_SETFD 2
#define F_GETFL 3
#define F_SETFL 4
#define F_GETLK 5
#define F_SETLK 6
#define F_SETLKW 7
#define F_DUPFD_CLOEXEC 1030
#define FD_CLOEXEC 1
#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2
#define FALLOC_FL_KEEP_SIZE 1
#define POSIX_FADV_NORMAL 0
#define POSIX_FADV_RANDOM 1
#define POSIX_FADV_SEQUENTIAL 2
#define POSIX_FADV_WILLNEED 3
#define POSIX_FADV_DONTNEED 4
#define POSIX_FADV_NOREUSE 5

struct bionic_flock {
    int16_t l_type;
    int16_t l_whence;
    int64_t l_start;
    int64_t l_len;
    int32_t l_pid;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int open(const char* path, int flags, ...);
BIONIC_API int open64(const char* path, int flags, ...);
BIONIC_API int openat(int dirfd, const char* path, int flags, ...);
BIONIC_API int openat64(int dirfd, const char* path, int flags, ...);
BIONIC_API int creat(const char* path, uint32_t mode);
BIONIC_API int creat64(const char* path, uint32_t mode);
BIONIC_API int fcntl(int fd, int command, ...);
BIONIC_API int fallocate(int fd, int mode, int64_t offset, int64_t length);
BIONIC_API int fallocate64(int fd, int mode, int64_t offset, int64_t length);
BIONIC_API int posix_fallocate(int fd, int64_t offset, int64_t length);
BIONIC_API int posix_fallocate64(int fd, int64_t offset, int64_t length);
BIONIC_API int posix_fadvise(int fd, int64_t offset, int64_t length, int advice);
BIONIC_API int posix_fadvise64(int fd, int64_t offset, int64_t length, int advice);

#ifdef __cplusplus
}
#endif
