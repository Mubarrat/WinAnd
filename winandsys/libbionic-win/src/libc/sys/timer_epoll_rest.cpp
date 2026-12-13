#include "libc/errno.h"
#include "libc/poll.h"
#include "libc/signal.h"
#include "libc/sys/epoll.h"
#include "libc/sys/pidfd.h"
#include "libc/sys/select.h"
#include "libc/sys/time.h"
#include "libc/sys/timerfd.h"
#include "libc/time.h"
#include "libc/unistd.h"

#include <Windows.h>
#include <climits>
#include <cstring>

// POSIX timers (timer_create family) backed by the guest timerfd VFS where
// possible; epoll_pwait variants delegate to epoll_wait after applying the
// signal mask for the wait duration.

extern "C" BIONIC_CALL int bionic_timer_create(int clock_id, void* sevp, uintptr_t* timer_id) {
    (void)sevp;
    if (!timer_id) { errno = 14; return -1; }
    const int fd = timerfd_create(clock_id, 0);
    if (fd < 0) return -1;
    *timer_id = static_cast<uintptr_t>(fd);
    return 0;
}
extern "C" BIONIC_CALL int bionic_timer_delete(uintptr_t timer_id) {
    return close(static_cast<int>(timer_id));
}
extern "C" BIONIC_CALL int bionic_timer_settime(uintptr_t timer_id, int flags, const void* value, void* old_value) {
    struct FullItimerspec { bionic_timespec interval; bionic_timespec value; };
    const auto* spec = static_cast<const FullItimerspec*>(value);
    auto* old = static_cast<FullItimerspec*>(old_value);
    return timerfd_settime(static_cast<int>(timer_id), flags, reinterpret_cast<const bionic_itimerspec*>(spec),
                           old ? reinterpret_cast<bionic_itimerspec*>(old) : nullptr);
}
extern "C" BIONIC_CALL int bionic_timer_gettime(uintptr_t timer_id, void* value) {
    return timerfd_gettime(static_cast<int>(timer_id), static_cast<bionic_itimerspec*>(value));
}
extern "C" BIONIC_CALL int bionic_timer_getoverrun(uintptr_t timer_id) {
    (void)timer_id;
    return 0;
}
// __timer_* internal spellings share the same cores.
extern "C" BIONIC_CALL int bionic___timer_create(int clock_id, void* sevp, uintptr_t* timer_id) {
    return bionic_timer_create(clock_id, sevp, timer_id);
}
extern "C" BIONIC_CALL int bionic___timer_delete(uintptr_t timer_id) { return bionic_timer_delete(timer_id); }
extern "C" BIONIC_CALL int bionic___timer_settime(uintptr_t timer_id, int flags, const void* value, void* old_value) {
    return bionic_timer_settime(timer_id, flags, value, old_value);
}
extern "C" BIONIC_CALL int bionic___timer_gettime(uintptr_t timer_id, void* value) {
    return bionic_timer_gettime(timer_id, value);
}
extern "C" BIONIC_CALL int bionic___timer_getoverrun(uintptr_t timer_id) { return bionic_timer_getoverrun(timer_id); }

extern "C" BIONIC_CALL int bionic_epoll_pwait(int epoll_fd, epoll_event* events, int count, int timeout_ms,
                                              const bionic_sigset_t* mask) {
    bionic_sigset_t previous = 0;
    const bool has_mask = mask != nullptr;
    if (has_mask) pthread_sigmask(BIONIC_SIG_SETMASK, mask, &previous);
    const int result = epoll_wait(epoll_fd, events, count, timeout_ms);
    const int saved = errno;
    if (has_mask) pthread_sigmask(BIONIC_SIG_SETMASK, &previous, nullptr);
    errno = saved;
    return result;
}
extern "C" BIONIC_CALL int bionic_epoll_pwait64(int epoll_fd, epoll_event* events, int count, int timeout_ms,
                                                const bionic_sigset64_t* mask) {
    return bionic_epoll_pwait(epoll_fd, events, count, timeout_ms,
                              reinterpret_cast<const bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic_epoll_pwait2(int epoll_fd, epoll_event* events, int count,
                                                const bionic_timespec* timeout, const bionic_sigset_t* mask) {
    int timeout_ms = -1;
    if (timeout) {
        const int64_t total_ms = timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000;
        timeout_ms = total_ms > INT_MAX ? INT_MAX : static_cast<int>(total_ms);
        if (timeout->tv_nsec % 1000000 && timeout_ms < INT_MAX) ++timeout_ms;
    }
    return bionic_epoll_pwait(epoll_fd, events, count, timeout_ms, mask);
}
extern "C" BIONIC_CALL int bionic_epoll_pwait2_64(int epoll_fd, epoll_event* events, int count,
                                                  const bionic_timespec* timeout, const bionic_sigset64_t* mask) {
    return bionic_epoll_pwait2(epoll_fd, events, count, timeout,
                               reinterpret_cast<const bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic___epoll_pwait(int epoll_fd, epoll_event* events, int count, int timeout_ms,
                                                const bionic_sigset_t* mask) {
    return bionic_epoll_pwait(epoll_fd, events, count, timeout_ms, mask);
}

extern "C" BIONIC_CALL int bionic___ppoll(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
                                          const bionic_sigset_t* mask) {
    (void)mask;
    int timeout_ms = -1;
    if (timeout) timeout_ms = static_cast<int>(timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000);
    return poll(fds, count, timeout_ms);
}
extern "C" BIONIC_CALL int bionic_ppoll64(struct pollfd* fds, nfds_t count, const bionic_timespec* timeout,
                                          const bionic_sigset64_t* mask) {
    return bionic___ppoll(fds, count, timeout, reinterpret_cast<const bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic_select(int nfds, bionic_fd_set* readfds, bionic_fd_set* writefds,
                                         bionic_fd_set* exceptfds, bionic_timeval* timeout);

extern "C" BIONIC_CALL int bionic_pselect(int nfds, void* readfds, void* writefds, void* exceptfds,
                                          const bionic_timespec* timeout, const bionic_sigset_t* mask) {
    bionic_sigset_t previous = 0;
    const bool has_mask = mask != nullptr;
    if (has_mask) pthread_sigmask(BIONIC_SIG_SETMASK, mask, &previous);
    bionic_timeval tv{};
    bionic_timeval* tv_ptr = nullptr;
    if (timeout) {
        tv.tv_sec = timeout->tv_sec;
        tv.tv_usec = timeout->tv_nsec / 1000;
        tv_ptr = &tv;
    }
    const int result = bionic_select(nfds, static_cast<bionic_fd_set*>(readfds),
                                     static_cast<bionic_fd_set*>(writefds),
                                     static_cast<bionic_fd_set*>(exceptfds), tv_ptr);
    const int saved = errno;
    if (has_mask) pthread_sigmask(BIONIC_SIG_SETMASK, &previous, nullptr);
    errno = saved;
    return result;
}
extern "C" BIONIC_CALL int bionic_pselect64(int nfds, void* readfds, void* writefds, void* exceptfds,
                                            const bionic_timespec* timeout, const bionic_sigset64_t* mask) {
    return bionic_pselect(nfds, readfds, writefds, exceptfds, timeout,
                          reinterpret_cast<const bionic_sigset_t*>(mask));
}
extern "C" BIONIC_CALL int bionic___pselect6(int nfds, void* readfds, void* writefds, void* exceptfds,
                                             const bionic_timespec* timeout, const bionic_sigset_t* mask) {
    return bionic_pselect(nfds, readfds, writefds, exceptfds, timeout, mask);
}

extern "C" BIONIC_CALL int bionic_pidfd_getfd(int pidfd, int target_fd, unsigned flags) {
    (void)pidfd; (void)target_fd; (void)flags;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_pidfd_send_signal(int pidfd, int signal, bionic_siginfo_t* info, unsigned flags) {
    (void)pidfd; (void)info; (void)flags;
    errno = 38;
    (void)signal;
    return -1;
}

// time64 aliases: LP64 host times are already 64-bit.
extern "C" BIONIC_CALL int64_t bionic_timegm64(bionic_tm* tm) { return bionic_timegm(tm); }
extern "C" BIONIC_CALL int64_t bionic_timelocal64(bionic_tm* tm) { return bionic_timelocal(tm); }
extern "C" BIONIC_CALL int64_t bionic_mktime64(bionic_tm* tm) { return bionic_mktime(tm); }
extern "C" BIONIC_CALL int64_t bionic_mktime_z(const void* timezone, bionic_tm* tm) {
    (void)timezone;
    return bionic_mktime(tm);
}
extern "C" BIONIC_CALL bionic_tm* bionic_gmtime64_r(const int64_t* seconds, bionic_tm* out) {
    return bionic_gmtime_r(seconds, out);
}
extern "C" BIONIC_CALL bionic_tm* bionic_localtime64_r(const int64_t* seconds, bionic_tm* out) {
    return bionic_localtime_r(seconds, out);
}
extern "C" BIONIC_CALL bionic_tm* bionic_gmtime64(const int64_t* seconds) { return bionic_gmtime(seconds); }
extern "C" BIONIC_CALL bionic_tm* bionic_localtime64(const int64_t* seconds) { return bionic_localtime(seconds); }
extern "C" BIONIC_CALL bionic_tm* bionic_localtime_rz(const void* timezone, const int64_t* seconds, bionic_tm* out) {
    (void)timezone;
    return bionic_localtime_r(seconds, out);
}
extern "C" BIONIC_CALL char* bionic_asctime64(const bionic_tm* tm) { return bionic_asctime(tm); }
extern "C" BIONIC_CALL char* bionic_asctime64_r(const bionic_tm* tm, char* buffer) {
    return bionic_asctime_r(tm, buffer);
}
extern "C" BIONIC_CALL char* bionic_ctime64(const int64_t* seconds) { return bionic_ctime(seconds); }
extern "C" BIONIC_CALL char* bionic_ctime64_r(const int64_t* seconds, char* buffer) {
    return bionic_ctime_r(seconds, buffer);
}
extern "C" BIONIC_CALL int64_t bionic_timegm64_alias(const int64_t* value) { return *value; }

// itimer surface
struct BionicItimerval { bionic_timeval it_interval; bionic_timeval it_value; };
extern "C" BIONIC_CALL int bionic_getitimer(int which, bionic_timeval* value) {
    (void)which;
    if (!value) { errno = 14; return -1; }
    *value = {};
    return 0;
}
extern "C" BIONIC_CALL int bionic_setitimer(int which, const bionic_timeval* value, bionic_timeval* old_value) {
    (void)which;
    if (old_value) *old_value = {};
    (void)value;
    errno = 38;
    return -1;
}
extern "C" BIONIC_CALL int bionic_timespec_getres(int clock_id, bionic_timespec* resolution) {
    return clock_getres(clock_id, resolution);
}
