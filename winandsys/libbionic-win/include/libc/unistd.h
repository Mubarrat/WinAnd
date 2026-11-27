#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/bits/sysconf.h"

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int close(int fd);
BIONIC_API int getpid(void);
BIONIC_API int gettid(void);
BIONIC_API int isatty(int fd);
BIONIC_API int getpagesize(void);
BIONIC_API int64_t sysconf(int name);
BIONIC_API int dup(int fd);
BIONIC_API int dup2(int old_fd, int new_fd);
BIONIC_API int dup3(int old_fd, int new_fd, int flags);
BIONIC_API int64_t read(int fd, void* buffer, size_t size);
BIONIC_API int64_t write(int fd, const void* buffer, size_t size);
BIONIC_API int64_t lseek(int fd, int64_t offset, int whence);
BIONIC_API int64_t lseek64(int fd, int64_t offset, int whence);
BIONIC_API int64_t pread(int fd, void* buffer, size_t size, int64_t offset);
BIONIC_API int64_t pread64(int fd, void* buffer, size_t size, int64_t offset);
BIONIC_API int64_t pwrite(int fd, const void* buffer, size_t size, int64_t offset);
BIONIC_API int64_t pwrite64(int fd, const void* buffer, size_t size, int64_t offset);
BIONIC_API int ftruncate(int fd, int64_t length);
BIONIC_API int ftruncate64(int fd, int64_t length);
BIONIC_API int truncate(const char* path, int64_t length);
BIONIC_API int truncate64(const char* path, int64_t length);
BIONIC_API int fsync(int fd);
BIONIC_API int fdatasync(int fd);
BIONIC_API int getentropy(void* buffer, size_t size);
BIONIC_API unsigned int sleep(unsigned int seconds);
BIONIC_API int usleep(unsigned int microseconds);
BIONIC_API int pipe(int fds[2]);
BIONIC_API int pipe2(int fds[2], int flags);
BIONIC_API int64_t readlink(const char* path, char* buffer, size_t size);
BIONIC_API int64_t readlinkat(int dirfd, const char* path, char* buffer, size_t size);
BIONIC_API int chdir(const char* path);
BIONIC_API int fchdir(int fd);
BIONIC_API char* getcwd(char* buffer, size_t size);
BIONIC_API int unlink(const char* path);
BIONIC_API int unlinkat(int dirfd, const char* path, int flags);
BIONIC_API int rmdir(const char* path);
BIONIC_API int access(const char* path, int mode);
BIONIC_API int faccessat(int dirfd, const char* path, int mode, int flags);

#ifdef __cplusplus
}
#endif
