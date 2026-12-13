#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/time.h"
#include "libc/signal.h"

/* Android x86_64 uses LP64. Windows x64 uses LLP64. */
#if !defined(_M_X64)
#error This header targets the Android x86_64 pthread ABI on Windows x64.
#endif

typedef int64_t pthread_t;
typedef int pthread_key_t;
typedef int pthread_once_t;
typedef int64_t pthread_mutexattr_t;
typedef int64_t pthread_condattr_t;
typedef int64_t pthread_rwlockattr_t;
typedef int pthread_barrierattr_t;

#pragma push_macro("__reserved")
#undef __reserved
typedef struct {
    uint32_t flags;
    void* stack_base;
    size_t stack_size;
    size_t guard_size;
    int32_t sched_policy;
    int32_t sched_priority;
    char __reserved[16];
} pthread_attr_t;
#pragma pop_macro("__reserved")

typedef struct { int32_t __private[10]; } pthread_mutex_t;
typedef struct { int32_t __private[12]; } pthread_cond_t;
typedef struct { int32_t __private[14]; } pthread_rwlock_t;
typedef struct { int64_t __private[4]; } pthread_barrier_t;
typedef struct { int64_t __private; } pthread_spinlock_t;

enum {
    PTHREAD_MUTEX_NORMAL = 0,
    PTHREAD_MUTEX_RECURSIVE = 1,
    PTHREAD_MUTEX_ERRORCHECK = 2,
    PTHREAD_MUTEX_ERRORCHECK_NP = PTHREAD_MUTEX_ERRORCHECK,
    PTHREAD_MUTEX_RECURSIVE_NP = PTHREAD_MUTEX_RECURSIVE,
    PTHREAD_MUTEX_DEFAULT = PTHREAD_MUTEX_NORMAL
};

#define PTHREAD_MUTEX_INITIALIZER {{0}}
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP {{1 << 14}}
#define PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP {{2 << 14}}
#define PTHREAD_COND_INITIALIZER {{0}}
#define PTHREAD_COND_INITIALIZER_MONOTONIC_NP {{1 << 1}}
#define PTHREAD_RWLOCK_INITIALIZER {{0}}
#define PTHREAD_ONCE_INIT 0
#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED 1
#define PTHREAD_BARRIER_SERIAL_THREAD (-1)
#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_STACK_MIN 16384
#define PTHREAD_EXPLICIT_SCHED 0
#define PTHREAD_INHERIT_SCHED 1
#define PTHREAD_SCOPE_SYSTEM 0
#define PTHREAD_SCOPE_PROCESS 1
#define PTHREAD_PRIO_NONE 0
#define PTHREAD_PRIO_INHERIT 1
#define PTHREAD_PRIO_PROTECT 2
#define PTHREAD_KEYS_MAX 128
#define PTHREAD_DESTRUCTOR_ITERATIONS 4
#define PTHREAD_RWLOCK_PREFER_READER_NP 0
#define PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP 1

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int pthread_mutexattr_init(pthread_mutexattr_t* attr);
BIONIC_API int pthread_mutexattr_destroy(pthread_mutexattr_t* attr);
BIONIC_API int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* type);
BIONIC_API int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type);
BIONIC_API int pthread_mutexattr_getpshared(const pthread_mutexattr_t* attr, int* shared);
BIONIC_API int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int shared);
BIONIC_API int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr);
BIONIC_API int pthread_mutex_destroy(pthread_mutex_t* mutex);
BIONIC_API int pthread_mutex_lock(pthread_mutex_t* mutex);
BIONIC_API int pthread_mutex_trylock(pthread_mutex_t* mutex);
BIONIC_API int pthread_mutex_timedlock(pthread_mutex_t* mutex, const struct bionic_timespec* deadline);
BIONIC_API int pthread_mutex_clocklock(pthread_mutex_t* mutex, int clock,
                                      const struct bionic_timespec* deadline);
BIONIC_API int pthread_mutex_timedlock_monotonic_np(pthread_mutex_t* mutex,
                                                   const struct bionic_timespec* deadline);
BIONIC_API int pthread_mutex_unlock(pthread_mutex_t* mutex);

BIONIC_API int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr);
BIONIC_API int pthread_cond_destroy(pthread_cond_t* cond);
BIONIC_API int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);
BIONIC_API int pthread_cond_signal(pthread_cond_t* cond);
BIONIC_API int pthread_cond_broadcast(pthread_cond_t* cond);
BIONIC_API int pthread_condattr_init(pthread_condattr_t* attr);
BIONIC_API int pthread_condattr_destroy(pthread_condattr_t* attr);
BIONIC_API int pthread_condattr_getclock(const pthread_condattr_t* attr, int* clock);
BIONIC_API int pthread_condattr_setclock(pthread_condattr_t* attr, int clock);
BIONIC_API int pthread_condattr_getpshared(const pthread_condattr_t* attr, int* shared);
BIONIC_API int pthread_condattr_setpshared(pthread_condattr_t* attr, int shared);
BIONIC_API int pthread_cond_clockwait(pthread_cond_t* cond, pthread_mutex_t* mutex, int clock,
                                      const struct bionic_timespec* deadline);
BIONIC_API int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                      const struct bionic_timespec* deadline);
BIONIC_API int pthread_cond_timedwait_monotonic_np(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                                  const struct bionic_timespec* deadline);

BIONIC_API int pthread_once(pthread_once_t* once, void (BIONIC_CALL *init_routine)(void));

BIONIC_API int pthread_attr_init(pthread_attr_t* attr);
BIONIC_API int pthread_attr_destroy(pthread_attr_t* attr);
BIONIC_API int pthread_attr_getdetachstate(const pthread_attr_t* attr, int* state);
BIONIC_API int pthread_attr_setdetachstate(pthread_attr_t* attr, int state);
BIONIC_API int pthread_attr_getstacksize(const pthread_attr_t* attr, size_t* size);
BIONIC_API int pthread_attr_getstack(const pthread_attr_t* attr, void** base, size_t* size);
BIONIC_API int pthread_attr_setguardsize(pthread_attr_t* attr, size_t size);
BIONIC_API int pthread_attr_getguardsize(const pthread_attr_t* attr, size_t* size);
struct sched_param;
BIONIC_API int pthread_attr_getschedparam(const pthread_attr_t* attr, struct sched_param* param);
BIONIC_API int pthread_attr_setstacksize(pthread_attr_t* attr, size_t size);
BIONIC_API int pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                              void* (BIONIC_CALL *start_routine)(void*), void* argument);
BIONIC_API int pthread_join(pthread_t thread, void** result);
BIONIC_API int pthread_detach(pthread_t thread);
BIONIC_API pthread_t pthread_self(void);
BIONIC_API int pthread_getattr_np(pthread_t thread, pthread_attr_t* attr);
BIONIC_API int pthread_gettid_np(pthread_t thread);
BIONIC_API int pthread_getcpuclockid(pthread_t thread, int* clock);
struct sched_param;
BIONIC_API int pthread_getschedparam(pthread_t thread, int* policy, struct sched_param* param);
BIONIC_API int pthread_setschedparam(pthread_t thread, int policy, const struct sched_param* param);
BIONIC_API int pthread_setschedprio(pthread_t thread, int priority);
BIONIC_API int pthread_kill(pthread_t thread, int signal);
BIONIC_API int pthread_getname_np(pthread_t thread, char* name, size_t size);
BIONIC_API int pthread_setname_np(pthread_t thread, const char* name);
BIONIC_API int pthread_equal(pthread_t left, pthread_t right);
BIONIC_API __attribute__((noreturn)) void pthread_exit(void* result);
BIONIC_API int pthread_key_create(pthread_key_t* key, void (BIONIC_CALL *destructor)(void*));
BIONIC_API int pthread_key_delete(pthread_key_t key);
BIONIC_API int pthread_setspecific(pthread_key_t key, const void* value);
BIONIC_API void* pthread_getspecific(pthread_key_t key);

BIONIC_API int pthread_rwlockattr_init(pthread_rwlockattr_t* attr);
BIONIC_API int pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr);
BIONIC_API int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t* attr, int* shared);
BIONIC_API int pthread_rwlockattr_setpshared(pthread_rwlockattr_t* attr, int shared);
BIONIC_API int pthread_rwlockattr_getkind_np(const pthread_rwlockattr_t* attr, int* kind);
BIONIC_API int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t* attr, int kind);
BIONIC_API int pthread_rwlock_init(pthread_rwlock_t* lock, const pthread_rwlockattr_t* attr);
BIONIC_API int pthread_rwlock_destroy(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_rdlock(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_wrlock(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_tryrdlock(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_trywrlock(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_unlock(pthread_rwlock_t* lock);
BIONIC_API int pthread_rwlock_clockrdlock(pthread_rwlock_t* lock, int clock,
                                         const struct bionic_timespec* deadline);
BIONIC_API int pthread_rwlock_clockwrlock(pthread_rwlock_t* lock, int clock,
                                         const struct bionic_timespec* deadline);
BIONIC_API int pthread_rwlock_timedrdlock(pthread_rwlock_t* lock,
                                         const struct bionic_timespec* deadline);
BIONIC_API int pthread_rwlock_timedwrlock(pthread_rwlock_t* lock,
                                         const struct bionic_timespec* deadline);
BIONIC_API int pthread_rwlock_timedrdlock_monotonic_np(pthread_rwlock_t* lock,
                                                      const struct bionic_timespec* deadline);
BIONIC_API int pthread_rwlock_timedwrlock_monotonic_np(pthread_rwlock_t* lock,
                                                      const struct bionic_timespec* deadline);

BIONIC_API int pthread_barrierattr_init(pthread_barrierattr_t* attr);
BIONIC_API int pthread_barrierattr_destroy(pthread_barrierattr_t* attr);
BIONIC_API int pthread_barrierattr_getpshared(const pthread_barrierattr_t* attr, int* shared);
BIONIC_API int pthread_barrierattr_setpshared(pthread_barrierattr_t* attr, int shared);
BIONIC_API int pthread_barrier_init(pthread_barrier_t* barrier, const pthread_barrierattr_t* attr,
                                   unsigned count);
BIONIC_API int pthread_barrier_destroy(pthread_barrier_t* barrier);
BIONIC_API int pthread_barrier_wait(pthread_barrier_t* barrier);

BIONIC_API int pthread_spin_init(pthread_spinlock_t* lock, int shared);
BIONIC_API int pthread_spin_destroy(pthread_spinlock_t* lock);
BIONIC_API int pthread_spin_lock(pthread_spinlock_t* lock);
BIONIC_API int pthread_spin_trylock(pthread_spinlock_t* lock);
BIONIC_API int pthread_spin_unlock(pthread_spinlock_t* lock);

BIONIC_API int pthread_atfork(void (BIONIC_CALL *prepare)(void), void (BIONIC_CALL *parent)(void), void (BIONIC_CALL *child)(void));
BIONIC_API int pthread_attr_getinheritsched(const pthread_attr_t* attr, int* inheritsched);
BIONIC_API int pthread_attr_setinheritsched(pthread_attr_t* attr, int inheritsched);
BIONIC_API int pthread_attr_getscope(const pthread_attr_t* attr, int* scope);
BIONIC_API int pthread_attr_setscope(pthread_attr_t* attr, int scope);
BIONIC_API int pthread_attr_getschedpolicy(const pthread_attr_t* attr, int* policy);
BIONIC_API int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy);
BIONIC_API int pthread_attr_setschedparam(pthread_attr_t* attr, const struct sched_param* param);
BIONIC_API int pthread_attr_getstackaddr(const pthread_attr_t* attr, void** stackaddr);
BIONIC_API int pthread_attr_setstackaddr(pthread_attr_t* attr, void* stackaddr);
BIONIC_API int pthread_attr_setstack(pthread_attr_t* attr, void* stackaddr, size_t stacksize);
BIONIC_API int pthread_cond_timedwait_monotonic(pthread_cond_t* cond, pthread_mutex_t* mutex, const struct bionic_timespec* deadline);
BIONIC_API int pthread_cond_timedwait_relative_np(pthread_cond_t* cond, pthread_mutex_t* mutex, const struct bionic_timespec* relative);
BIONIC_API int pthread_cond_timeout_np(pthread_cond_t* cond, pthread_mutex_t* mutex, uint64_t* timeout_ns);
BIONIC_API int pthread_getaffinity_np(pthread_t thread, size_t size, void* mask);
BIONIC_API int pthread_setaffinity_np(pthread_t thread, size_t size, const void* mask);
BIONIC_API int pthread_mutex_lock_timeout_np(pthread_mutex_t* mutex, uint64_t nanoseconds);
BIONIC_API int pthread_mutexattr_getprotocol(const pthread_mutexattr_t* attr, int* protocol);
BIONIC_API int pthread_mutexattr_setprotocol(pthread_mutexattr_t* attr, int protocol);
BIONIC_API int pthread_sigqueue(pthread_t thread, int signal, union bionic_sigval value);

#ifdef __cplusplus
}
#endif
