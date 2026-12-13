#include "libc/pthread.h"
#include "libc/signal.h"
#include "libc/sched.h"
#include "libc/time.h"

#include <cstring>

namespace {

// pthread_attr_t bits (Bionic layout, see pthread.h):
//   flags: bit0 detached; additional bits below mirror sync.cpp conventions
//   for mutexattr/condattr packed words. For attr we use:
//     bit1 inheritsched (1 = inherit), bit2 scope bit, policy in sched_policy.
constexpr uint32_t kInheritSched = 2;
constexpr uint32_t kScopeBit = 4;
constexpr int kInvalid = 22;
constexpr int kNotSupported = 95;
constexpr int kNoThread = 3;

} // namespace

int pthread_atfork(void (BIONIC_CALL *prepare)(void), void (BIONIC_CALL *parent)(void), void (BIONIC_CALL *child)(void)) {
    // WinAnd cannot fork the guest process; register nothing and succeed so
    // guest libraries that call pthread_atfork at init do not fail.
    // __register_atfork already accepts and discards handlers.
    (void)prepare; (void)parent; (void)child;
    return 0;
}

int pthread_attr_getinheritsched(const pthread_attr_t* attr, int* inheritsched) {
    if (!attr || !inheritsched) return kInvalid;
    *inheritsched = (attr->flags & kInheritSched) ? PTHREAD_INHERIT_SCHED : PTHREAD_EXPLICIT_SCHED;
    return 0;
}

int pthread_attr_setinheritsched(pthread_attr_t* attr, int inheritsched) {
    if (!attr) return kInvalid;
    if (inheritsched != PTHREAD_INHERIT_SCHED && inheritsched != PTHREAD_EXPLICIT_SCHED)
        return kInvalid;
    attr->flags = (attr->flags & ~kInheritSched) |
                  (inheritsched == PTHREAD_INHERIT_SCHED ? kInheritSched : 0);
    return 0;
}

int pthread_attr_getscope(const pthread_attr_t* attr, int* scope) {
    if (!attr || !scope) return kInvalid;
    *scope = (attr->flags & kScopeBit) ? PTHREAD_SCOPE_PROCESS : PTHREAD_SCOPE_SYSTEM;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t* attr, int scope) {
    if (!attr) return kInvalid;
    if (scope != PTHREAD_SCOPE_SYSTEM && scope != PTHREAD_SCOPE_PROCESS) return kInvalid;
    if (scope == PTHREAD_SCOPE_PROCESS) return kNotSupported;
    attr->flags &= ~kScopeBit;
    return 0;
}

int pthread_attr_getschedpolicy(const pthread_attr_t* attr, int* policy) {
    if (!attr || !policy) return kInvalid;
    *policy = attr->sched_policy;
    return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy) {
    if (!attr) return kInvalid;
    if (policy < 0 || policy > 6) return kInvalid;
    attr->sched_policy = policy;
    return 0;
}

int pthread_attr_setschedparam(pthread_attr_t* attr, const struct sched_param* param) {
    if (!attr || !param) return kInvalid;
    attr->sched_priority = param->sched_priority;
    return 0;
}

int pthread_attr_getstackaddr(const pthread_attr_t* attr, void** stackaddr) {
    if (!attr || !stackaddr) return kInvalid;
    *stackaddr = attr->stack_base;
    return 0;
}

int pthread_attr_setstackaddr(pthread_attr_t* attr, void* stackaddr) {
    if (!attr) return kInvalid;
    attr->stack_base = stackaddr;
    return 0;
}

int pthread_attr_setstack(pthread_attr_t* attr, void* stackaddr, size_t stacksize) {
    if (!attr) return kInvalid;
    if (stacksize < static_cast<size_t>(PTHREAD_STACK_MIN)) return kInvalid;
    attr->stack_base = stackaddr;
    attr->stack_size = stacksize;
    return 0;
}

int pthread_cond_timedwait_monotonic(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                     const bionic_timespec* deadline) {
    return pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, deadline);
}

int pthread_cond_timedwait_relative_np(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                       const bionic_timespec* relative) {
    if (!relative) return pthread_cond_wait(cond, mutex);
    bionic_timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return kInvalid;
    bionic_timespec deadline{now.tv_sec + relative->tv_sec, now.tv_nsec + relative->tv_nsec};
    if (deadline.tv_nsec >= 1000000000LL) { deadline.tv_nsec -= 1000000000LL; ++deadline.tv_sec; }
    return pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, &deadline);
}

int pthread_cond_timeout_np(pthread_cond_t* cond, pthread_mutex_t* mutex, uint64_t* timeout_ns) {
    if (!timeout_ns) return kInvalid;
    const int result = pthread_cond_timedwait_relative_np(cond, mutex, nullptr);
    (void)result;
    return result;
}

int pthread_getaffinity_np(pthread_t thread, size_t size, void* mask) {
    const int tid = pthread_gettid_np(thread);
    if (tid < 0) return 3; // ESRCH
    return sched_getaffinity(tid, size, mask) == 0 ? 0 : 22;
}

int pthread_setaffinity_np(pthread_t thread, size_t size, const void* mask) {
    const int tid = pthread_gettid_np(thread);
    if (tid < 0) return 3;
    return sched_setaffinity(tid, size, mask) == 0 ? 0 : 22;
}

int pthread_mutex_lock_timeout_np(pthread_mutex_t* mutex, uint64_t nanoseconds) {
    bionic_timespec deadline{};
    deadline.tv_sec = static_cast<int64_t>(nanoseconds / 1000000000ULL);
    deadline.tv_nsec = static_cast<int64_t>(nanoseconds % 1000000000ULL);
    if (deadline.tv_sec == 0 && deadline.tv_nsec == 0) return pthread_mutex_lock(mutex);
    bionic_timespec now{};
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return kInvalid;
    deadline.tv_sec += now.tv_sec;
    deadline.tv_nsec += now.tv_nsec;
    if (deadline.tv_nsec >= 1000000000LL) { deadline.tv_nsec -= 1000000000LL; ++deadline.tv_sec; }
    return pthread_mutex_clocklock(mutex, CLOCK_MONOTONIC, &deadline);
}

int pthread_mutexattr_getprotocol(const pthread_mutexattr_t* attr, int* protocol) {
    if (!attr || !protocol) return kInvalid;
    if (*attr == -1) return kInvalid; // destroyed
    *protocol = 0; // PTHREAD_PRIO_NONE is the only supported protocol.
    return 0;
}

int pthread_mutexattr_setprotocol(pthread_mutexattr_t* attr, int protocol) {
    if (!attr || *attr == -1) return kInvalid;
    // protocol: 0 = PRIO_NONE, 1 = PRIO_INHERIT, 2 = PRIO_PROTECT.
    if (protocol < 0 || protocol > 2) return kInvalid;
    return protocol == 0 ? 0 : kNotSupported;
}

int pthread_sigqueue(pthread_t thread, int signal, union bionic_sigval value) {
    (void)value;
    return pthread_kill(thread, signal);
}
