#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/signal.h"
#include "libc/sys/epoll.h"
#include "libc/sys/select.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
#include "libc/sys/mman.h"
#include "libc/sys/resource.h"
#include "libc/sys/statfs.h"
#include "libc/sys/statvfs.h"
#include "libc/sys/vfs.h"
#include "libc/sys/wait.h"
#include "libc/sched.h"
#include "libc/malloc.h"
#include "libc/sys/time.h"
#include "libc/time.h"
#include "libc/unistd.h"

#include <cstring>

// __-prefixed syscall wrappers: AOSP exports both the libc names and these
// underlying forms. Each forwards to the public implementation.

extern "C" BIONIC_CALL int bionic___open(const char* path, int flags, uint32_t mode) {
    return open(path, flags, mode);
}
extern "C" BIONIC_CALL int bionic___openat(int dirfd, const char* path, int flags, uint32_t mode) {
    return openat(dirfd, path, flags, mode);
}
extern "C" BIONIC_CALL int bionic_fcntl_impl(int fd, int command, uintptr_t argument);
extern "C" BIONIC_CALL int bionic_ioctl_impl(int fd, int request, uintptr_t argument);

extern "C" BIONIC_CALL int bionic___fcntl64(int fd, int command, int64_t argument) {
    return bionic_fcntl_impl(fd, command, static_cast<uintptr_t>(argument));
}
extern "C" BIONIC_CALL int bionic___ioctl(int fd, unsigned long request, void* argument) {
    return bionic_ioctl_impl(fd, static_cast<int>(request), reinterpret_cast<uintptr_t>(argument));
}
extern "C" BIONIC_CALL int bionic___connect(int fd, const bionic_sockaddr* address, bionic_socklen_t length) {
    return bionic_connect(fd, address, length);
}
extern "C" BIONIC_CALL int bionic___socket(int domain, int type, int protocol) {
    return bionic_socket(domain, type, protocol);
}
extern "C" BIONIC_CALL int bionic___accept4(int fd, bionic_sockaddr* address, bionic_socklen_t* length, int flags) {
    return bionic_accept4(fd, address, length, flags);
}
extern "C" BIONIC_CALL int bionic___getpid(void) { return getpid(); }
extern "C" BIONIC_CALL int bionic___gettid(void) { return gettid(); }
extern "C" BIONIC_CALL int bionic___getcwd(char* buffer, size_t size) { return getcwd(buffer, size) ? 0 : -1; }
extern "C" BIONIC_CALL int bionic___getpriority(int which, uint32_t who) { return getpriority(which, who); }
// __epoll_pwait is defined in timer_epoll_rest.cpp (single definition).
extern "C" BIONIC_CALL int64_t bionic___llseek(int fd, int64_t offset, int whence, int64_t* result) {
    const int64_t spot = lseek(fd, offset, whence);
    if (result) *result = spot;
    return spot < 0 ? -1 : 0;
}
extern "C" BIONIC_CALL int bionic___ppoll_fwd(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
                                               const bionic_sigset_t* mask);
extern "C" BIONIC_CALL int bionic___statfs64(const char* path, struct statfs* result) {
    return statfs(path, result);
}
extern "C" BIONIC_CALL int bionic___fstatfs64(int fd, struct statfs* result) {
    return fstatfs(fd, result);
}
extern "C" BIONIC_CALL int bionic___sched_getaffinity(int tid, size_t size, void* mask) {
    return sched_getaffinity(tid, size, mask);
}
extern "C" BIONIC_CALL int bionic___wait4(int pid, int* status, int options, void* usage) {
    return static_cast<int>(bionic_wait4(pid, status, options, usage));
}
extern "C" BIONIC_CALL int bionic___waitid(int type, unsigned id, bionic_siginfo_t* info, int options) {
    return waitid(type, id, info, options);
}
extern "C" BIONIC_CALL int bionic___fadvise64(int fd, int64_t offset, int64_t length, int advice) {
    (void)offset; (void)length; (void)advice;
    return 0;
}
extern "C" BIONIC_CALL int bionic___getdents64(int fd, void* buffer, size_t count) {
    (void)fd; (void)buffer; (void)count;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic___getcpu(unsigned* cpu, unsigned* node, void* cache) {
    if (cache) std::memset(cache, 0, 24);
    if (cpu) *cpu = static_cast<unsigned>(sched_getcpu());
    if (node) *node = 0;
    return 0;
}
extern "C" BIONIC_CALL int bionic___mmap2(void* address, size_t length, int protection, int flags, int fd, int64_t offset) {
    (void)flags;
    return static_cast<int>(reinterpret_cast<intptr_t>(mmap(address, length, protection, flags, fd, offset)));
}
extern "C" BIONIC_CALL int bionic___reboot(int magic) { return bionic_reboot(magic); }
extern "C" BIONIC_CALL int64_t bionic___ptrace(int request, int pid, void* address, void* data) {
    (void)request; (void)pid; (void)address; (void)data;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int* bionic___errno(void) { return __errno(); }
extern "C" BIONIC_CALL void bionic_immediate_exit(int status);
extern "C" BIONIC_CALL void bionic___exit(int status) {
    bionic_immediate_exit(status);
}
extern "C" BIONIC_CALL int bionic___sigaction(int signal, const bionic_sigaction* action, bionic_sigaction* old_action) {
    return sigaction(signal, action, old_action);
}
extern "C" BIONIC_CALL int bionic___rt_sigaction(int signal, const bionic_sigaction* action, bionic_sigaction* old_action, size_t sigset_size) {
    (void)sigset_size;
    return sigaction(signal, action, old_action);
}
extern "C" BIONIC_CALL int bionic___rt_sigpending(bionic_sigset_t* set) { return bionic_sigpending(set); }
extern "C" BIONIC_CALL int bionic___rt_sigprocmask(int how, const bionic_sigset_t* mask, bionic_sigset_t* old) {
    return sigprocmask(how, mask, old);
}
extern "C" BIONIC_CALL int bionic___rt_sigsuspend(const bionic_sigset_t* mask) { return bionic_sigsuspend(mask); }
extern "C" BIONIC_CALL int bionic___rt_sigtimedwait(const bionic_sigset_t* mask, bionic_siginfo_t* info,
                                                    const bionic_timespec* timeout) {
    return bionic_sigtimedwait(mask, info, timeout);
}
extern "C" BIONIC_CALL int bionic___sched_cpucount(size_t size, const void* set) { return __sched_cpucount(size, set); }
extern "C" BIONIC_CALL void* bionic___sched_cpualloc(int count) {
    (void)count;
    return bionic_calloc(1, 128);
}
extern "C" BIONIC_CALL void bionic___sched_cpufree(void* set) { bionic_free(set); }
