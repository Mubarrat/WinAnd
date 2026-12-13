#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/bits/sysconf.h"

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#define _PC_FILESIZEBITS 0
#define _PC_LINK_MAX 1
#define _PC_MAX_CANON 2
#define _PC_MAX_INPUT 3
#define _PC_NAME_MAX 4
#define _PC_PATH_MAX 5
#define _PC_PIPE_BUF 6
#define _PC_2_SYMLINKS 7
#define _PC_ALLOC_SIZE_MIN 8
#define _PC_REC_INCR_XFER_SIZE 9
#define _PC_REC_MAX_XFER_SIZE 10
#define _PC_REC_MIN_XFER_SIZE 11
#define _PC_REC_XFER_ALIGN 12
#define _PC_SYMLINK_MAX 13
#define _PC_CHOWN_RESTRICTED 14
#define _PC_NO_TRUNC 15
#define _PC_VDISABLE 16
#define _PC_ASYNC_IO 17
#define _PC_PRIO_IO 18
#define _PC_SYNC_IO 19

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int close(int fd);
BIONIC_API int getpid(void);
BIONIC_API int getppid(void);
BIONIC_API int gettid(void);
BIONIC_API int setsid(void);
BIONIC_API int fork(void);
BIONIC_API int vfork(void);
BIONIC_API int execvp(const char* file, char* const argv[]);
BIONIC_API int execv(const char* path, char* const argv[]);
BIONIC_API int execve(const char* path, char* const argv[], char* const envp[]);
BIONIC_API uint32_t getuid(void);
BIONIC_API uint32_t geteuid(void);
BIONIC_API uint32_t getgid(void);
BIONIC_API int setuid(uint32_t uid);
BIONIC_API int setgid(uint32_t gid);
BIONIC_API int seteuid(uint32_t uid);
BIONIC_API int setegid(uint32_t gid);
BIONIC_API int setreuid(uint32_t real, uint32_t effective);
BIONIC_API int setregid(uint32_t real, uint32_t effective);
BIONIC_API int setresuid(uint32_t real, uint32_t effective, uint32_t saved);
BIONIC_API int setresgid(uint32_t real, uint32_t effective, uint32_t saved);
BIONIC_API uint32_t getegid(void);
BIONIC_API int getgroups(int count, uint32_t* groups);
BIONIC_API int setgroups(size_t count, const uint32_t* groups);
BIONIC_API int fchown(int fd, uint32_t user, uint32_t group);
BIONIC_API int chown(const char* path, uint32_t user, uint32_t group);
BIONIC_API int lchown(const char* path, uint32_t user, uint32_t group);
BIONIC_API int getpgid(int pid);
BIONIC_API int getpgrp(void);
BIONIC_API int setpgid(int pid, int group);
BIONIC_API int symlink(const char* target, const char* path);
BIONIC_API int symlinkat(const char* target, int dirfd, const char* path);
BIONIC_API int isatty(int fd);
BIONIC_API int getpagesize(void);
BIONIC_API int64_t sysconf(int name);
BIONIC_API int64_t pathconf(const char* path, int name);
BIONIC_API int64_t fpathconf(int fd, int name);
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
BIONIC_API int64_t bionic_splice(int fd_in, int64_t* offset_in, int fd_out,
                                 int64_t* offset_out, size_t length, unsigned int flags);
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
BIONIC_API int bionic_gethostname(char* name, size_t capacity);
BIONIC_API int fchdir(int fd);
BIONIC_API char* getcwd(char* buffer, size_t size);
BIONIC_API int unlink(const char* path);
BIONIC_API int unlinkat(int dirfd, const char* path, int flags);
BIONIC_API int link(const char* source, const char* destination);
BIONIC_API int linkat(int source_fd, const char* source, int destination_fd,
                      const char* destination, int flags);
BIONIC_API int rmdir(const char* path);
BIONIC_API int access(const char* path, int mode);
BIONIC_API int faccessat(int dirfd, const char* path, int mode, int flags);

BIONIC_API unsigned int bionic_alarm(unsigned int seconds);
BIONIC_API int bionic_nice(int increment);
BIONIC_API int bionic_pause(void);
BIONIC_API int bionic_acct(const char* filename);
BIONIC_API int bionic_chroot(const char* path);
BIONIC_API int bionic_clone3(void* args, size_t size);
BIONIC_API int bionic_getdomainname(char* name, size_t length);
BIONIC_API int bionic_sethostname(const char* name, size_t length);
BIONIC_API int bionic_setdomainname(const char* name, size_t length);
BIONIC_API int bionic_close_range(unsigned first, unsigned last, int flags);
BIONIC_API int bionic_personality(unsigned long personality);
BIONIC_API int bionic_reboot(int magic);
BIONIC_API int bionic_setns(int fd, int nstype);
BIONIC_API int bionic_swapon(const char* path, int flags);
BIONIC_API int bionic_swapoff(const char* path);
BIONIC_API int bionic_umount(const char* target);
BIONIC_API int bionic_umount2(const char* target, int flags);
BIONIC_API int bionic_delete_module(const char* name, unsigned flags);
BIONIC_API int bionic_init_module(void* image, size_t length, const char* options);
BIONIC_API void bionic_sync(void);
BIONIC_API int bionic_syncfs(int fd);
BIONIC_API int64_t bionic_sync_file_range(int fd, int64_t offset, int64_t count, unsigned flags);
BIONIC_API int64_t bionic_copy_file_range(int fd_in, int64_t* offset_in, int fd_out, int64_t* offset_out, size_t length, unsigned flags);

#ifdef __cplusplus
}
#endif

#define splice bionic_splice
