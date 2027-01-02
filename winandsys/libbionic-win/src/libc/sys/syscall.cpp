#include "futex.h"
#include "winand/guest_syscall.h"

#include "libc/fcntl.h"
#include "libc/sched.h"
#include "libc/sys/epoll.h"
#include "libc/sys/eventfd.h"
#include "libc/sys/membarrier.h"
#include "libc/sys/mman.h"
#include "libc/sys/pidfd.h"
#include "libc/sys/socket.h"
#include "libc/sys/random.h"
#include "libc/sys/resource.h"
#include "libc/sys/stat.h"
#include "libc/sys/sysinfo.h"
#include "libc/sys/timerfd.h"
#include "libc/sys/inotify.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "libc/errno.h"

extern "C" BIONIC_CALL int bionic_prctl(int option, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);
int winand_guest_arch_prctl(int operation, uintptr_t argument);

// x86-64 Linux syscall numbers with the guest SysV C calling convention.
// The register and stack arguments have the same locations as integer varargs.
extern "C" BIONIC_CALL int64_t bionic_syscall_dispatch(int64_t number, uintptr_t a,
    uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f) {
    const auto fd = static_cast<int>(a);
    switch (number) {
    case 0: return read(fd, reinterpret_cast<void*>(b), c);
    case 1: return write(fd, reinterpret_cast<const void*>(b), c);
    case 3: return close(fd);
    case 44: return bionic_sendto(fd, reinterpret_cast<const void*>(b), c,
        static_cast<int>(d), reinterpret_cast<const bionic_sockaddr*>(e),
        static_cast<bionic_socklen_t>(f));
    case 45: return bionic_recvfrom(fd, reinterpret_cast<void*>(b), c, static_cast<int>(d),
        reinterpret_cast<bionic_sockaddr*>(e), reinterpret_cast<bionic_socklen_t*>(f));
    case 46: return bionic_sendmsg(fd, reinterpret_cast<const bionic_msghdr*>(b),
        static_cast<int>(c));
    case 47: return bionic_recvmsg(fd, reinterpret_cast<bionic_msghdr*>(b), static_cast<int>(c));
    case 5: return fstat(fd, reinterpret_cast<struct stat*>(b));
    case 8: return lseek64(fd, static_cast<int64_t>(b), static_cast<int>(c));
    case 9: return reinterpret_cast<int64_t>(mmap64(reinterpret_cast<void*>(a), b,
        static_cast<int>(c), static_cast<int>(d), static_cast<int>(e), static_cast<int64_t>(f)));
    case 10: return mprotect(reinterpret_cast<void*>(a), b, static_cast<int>(c));
    case 11: return munmap(reinterpret_cast<void*>(a), b);
    case 17: return pread64(fd, reinterpret_cast<void*>(b), c, static_cast<int64_t>(d));
    case 18: return pwrite64(fd, reinterpret_cast<const void*>(b), c, static_cast<int64_t>(d));
    case 24: return sched_yield();
    case 28: return madvise(reinterpret_cast<void*>(a), b, static_cast<int>(c));
    case 32: return dup(fd);
    case 33: return dup2(fd, static_cast<int>(b));
    case 39: return getpid();
    case 57: return fork();
    case 59: return execve(reinterpret_cast<const char*>(a), reinterpret_cast<char* const*>(b),
                           reinterpret_cast<char* const*>(c));
    case 89: return readlink(reinterpret_cast<const char*>(a), reinterpret_cast<char*>(b), c);
    case 95: return umask(static_cast<uint32_t>(a));
    case 97: return getrlimit(fd, reinterpret_cast<struct rlimit*>(b));
    case 99: return sysinfo(reinterpret_cast<struct sysinfo*>(a));
    case 133: return mknod(reinterpret_cast<const char*>(a), static_cast<uint32_t>(b), c);
    case 157: return bionic_prctl(static_cast<int>(a), b, c, d, e);
    case 158: return winand_guest_arch_prctl(static_cast<int>(a), b);
    case 186: return gettid();
    case 202: return guest_futex(reinterpret_cast<uint32_t*>(a), static_cast<int>(b),
        static_cast<uint32_t>(c), d, reinterpret_cast<uint32_t*>(e), static_cast<uint32_t>(f));
    case 213: return epoll_create(fd);
    case 228: return clock_gettime(static_cast<int>(a), reinterpret_cast<bionic_timespec*>(b));
    case 232: return epoll_wait(fd, reinterpret_cast<epoll_event*>(b), static_cast<int>(c), static_cast<int>(d));
    case 233: return epoll_ctl(fd, static_cast<int>(b), static_cast<int>(c), reinterpret_cast<epoll_event*>(d));
    case 253: return inotify_init();
    case 254: return inotify_add_watch(fd, reinterpret_cast<const char*>(b), static_cast<uint32_t>(c));
    case 255: return inotify_rm_watch(fd, static_cast<int>(b));
    case 257: return openat(fd, reinterpret_cast<const char*>(b), static_cast<int>(c),
                            static_cast<unsigned>(d));
    case 259: return mknodat(fd, reinterpret_cast<const char*>(b), static_cast<uint32_t>(c), d);
    case 267: return readlinkat(fd, reinterpret_cast<const char*>(b), reinterpret_cast<char*>(c), d);
    case 272: return unshare(static_cast<int>(a));
    case 283: return timerfd_create(fd, static_cast<int>(b));
    case 284: return eventfd(static_cast<unsigned>(a), 0);
    case 286: return timerfd_settime(fd, static_cast<int>(b),
        reinterpret_cast<const bionic_itimerspec*>(c), reinterpret_cast<bionic_itimerspec*>(d));
    case 287: return timerfd_gettime(fd, reinterpret_cast<bionic_itimerspec*>(b));
    case 290: return eventfd(static_cast<unsigned>(a), static_cast<int>(b));
    case 291: return epoll_create1(fd);
    case 292: return dup3(fd, static_cast<int>(b), static_cast<int>(c));
    case 294: return inotify_init1(fd);
    case 319: return memfd_create(reinterpret_cast<const char*>(a), static_cast<unsigned>(b));
    case 324: return bionic_membarrier(static_cast<int>(a), static_cast<int>(b));
    case 332: return statx(fd, reinterpret_cast<const char*>(b), static_cast<int>(c),
                           static_cast<unsigned>(d), reinterpret_cast<struct statx*>(e));
    case 318: return getrandom(reinterpret_cast<void*>(a), b, static_cast<unsigned>(c));
    case 434: return pidfd_open(static_cast<int>(a), static_cast<unsigned>(b));
    default:
        errno = 38;
        return -1;
    }
}

int64_t winand_guest_raw_syscall(int64_t number, uintptr_t a, uintptr_t b, uintptr_t c,
                                 uintptr_t d, uintptr_t e, uintptr_t f) {
    const int saved = errno;
    errno = 0;
    const auto result = bionic_syscall_dispatch(number, a, b, c, d, e, f);
    const int error = errno;
    errno = saved;
    return result == -1 && error ? -error : result;
}
