#include "libc/pthread.h"
#include "libc/time/clock.h"
#include "libc/sys/futex.h"
#include "libc/guest_callback.h"

#include <Windows.h>
#include <atomic>
#include <bit>
#include <limits>
// Must come last: it #undefs errno and redefines it to the guest TLS slot.
#include "libc/errno.h"

namespace {

// Android errno values are part of the guest ABI.
constexpr int kPermissionDenied = 1;
constexpr int kTryAgain = 11;
constexpr int kBusy = 16;
constexpr int kInvalid = 22;
constexpr int kDeadlock = 35;
constexpr int kNotSupported = 95;
constexpr int kTimedOut = 110;
constexpr int64_t kCondShared = 1;
constexpr int64_t kCondMonotonic = 2;

constexpr int kMutexAttrTypeMask = 0xf;
constexpr int kMutexAttrShared = 0x10;
constexpr int kMutexTypeShift = 14;
constexpr int32_t kDestroyed = -1;

static_assert(sizeof(pthread_t) == 8 && alignof(pthread_t) == 8);
static_assert(sizeof(pthread_attr_t) == 56 && alignof(pthread_attr_t) == 8);
static_assert(offsetof(pthread_attr_t, stack_base) == 8);
static_assert(offsetof(pthread_attr_t, stack_size) == 16);
static_assert(offsetof(pthread_attr_t, guard_size) == 24);
static_assert(offsetof(pthread_attr_t, sched_policy) == 32);
static_assert(offsetof(pthread_attr_t, sched_priority) == 36);
#pragma push_macro("__reserved")
#undef __reserved
static_assert(offsetof(pthread_attr_t, __reserved) == 40);
#pragma pop_macro("__reserved")
static_assert(sizeof(pthread_mutex_t) == 40 && alignof(pthread_mutex_t) == 4);
static_assert(sizeof(pthread_cond_t) == 48 && alignof(pthread_cond_t) == 4);
static_assert(sizeof(pthread_rwlock_t) == 56 && alignof(pthread_rwlock_t) == 4);
static_assert(sizeof(pthread_barrier_t) == 32 && alignof(pthread_barrier_t) == 8);
static_assert(sizeof(pthread_spinlock_t) == 8 && alignof(pthread_spinlock_t) == 8);
static_assert(sizeof(pthread_once_t) == 4 && alignof(pthread_once_t) == 4);
static_assert(sizeof(pthread_mutexattr_t) == 8 && alignof(pthread_mutexattr_t) == 8);
static_assert(sizeof(pthread_condattr_t) == 8 && alignof(pthread_condattr_t) == 8);
static_assert(sizeof(pthread_rwlockattr_t) == 8 && alignof(pthread_rwlockattr_t) == 8);
static_assert(sizeof(pthread_barrierattr_t) == 4 && alignof(pthread_barrierattr_t) == 4);
static_assert(sizeof(pthread_key_t) == 4 && alignof(pthread_key_t) == 4);

// All guest synchronization MUST use the single guest_futex queue: ART
// mixes raw FUTEX syscalls with libstdc++ condition variables (which
// land here), and separate WaitOnAddress queues lose wakeups across the
// boundary. Waiters on 64-bit words compare the low 32 bits and recheck
// their condition against the full word after waking.
// Returns 0=woken, 1=timeout/value-changed (recheck), -1=error.
int WaitWord(const void* address, uint32_t expected, DWORD timeout_ms) {
    bionic_timespec timeout{};
    const bionic_timespec* pointer = nullptr;
    if (timeout_ms != INFINITE) {
        timeout.tv_sec = timeout_ms / 1000;
        timeout.tv_nsec = static_cast<decltype(timeout.tv_nsec)>((timeout_ms % 1000) * 1000000);
        pointer = &timeout;
    }
    const int result = guest_futex(const_cast<uint32_t*>(static_cast<const uint32_t*>(address)),
                                   0 /* FUTEX_WAIT */, expected,
                                   reinterpret_cast<uintptr_t>(pointer), nullptr, 0);
    if (result == 0) return 0;
    return (errno == 110 || errno == 11) ? 1 : -1;
}

void WakeWord(const void* address, bool all) {
    guest_futex(const_cast<uint32_t*>(static_cast<const uint32_t*>(address)),
                1 /* FUTEX_WAKE */, all ? INT32_MAX : 1, 0, nullptr, 0);
}

int mutex_lock(pthread_mutex_t* mutex, bool try_only, int clock = CLOCK_REALTIME,
                const bionic_timespec* deadline = nullptr) {
    const auto type = mutex->__private[0];
    if (type == kDestroyed) return kInvalid;

    auto& owner_word = mutex->__private[1];
    auto& depth = mutex->__private[2];
    std::atomic_ref owner(owner_word);
    const auto self = static_cast<int32_t>(GetCurrentThreadId());
    for (;;) {
        int32_t expected = 0;
        if (owner.compare_exchange_strong(expected, self, std::memory_order_acquire,
                                          std::memory_order_relaxed)) {
            depth = 1;
            return 0;
        }
        if (expected == self && type == (PTHREAD_MUTEX_RECURSIVE << kMutexTypeShift)) {
            if (depth == (std::numeric_limits<int32_t>::max)()) return kTryAgain;
            ++depth;
            return 0;
        }
        if (try_only) return kBusy;
        if (expected == self && type == (PTHREAD_MUTEX_ERRORCHECK << kMutexTypeShift)) {
            return kDeadlock;
        }
        if (!bionic::valid_deadline(deadline)) return kInvalid;
        const DWORD timeout = bionic::wait_milliseconds(clock, deadline);
        if (timeout == 0) return kTimedOut;
        if (WaitWord(&owner_word, static_cast<uint32_t>(expected), timeout) < 0) return kInvalid;
    }
}

} // namespace

int pthread_mutexattr_init(pthread_mutexattr_t* attr) {
    *attr = 0;
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t* attr) {
    *attr = kDestroyed;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t* attr, int* type) {
    if (*attr == kDestroyed) return kInvalid;
    *type = static_cast<int>(*attr & kMutexAttrTypeMask);
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type) {
    if (*attr == kDestroyed || type < PTHREAD_MUTEX_NORMAL ||
        type > PTHREAD_MUTEX_ERRORCHECK) return kInvalid;
    *attr = (*attr & ~kMutexAttrTypeMask) | type;
    return 0;
}

int pthread_mutexattr_getpshared(const pthread_mutexattr_t* attr, int* shared) {
    if (*attr == kDestroyed) return kInvalid;
    *shared = (*attr & kMutexAttrShared) ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t* attr, int shared) {
    if (*attr == kDestroyed) return kInvalid;
    if (shared == PTHREAD_PROCESS_SHARED) {
        *attr |= kMutexAttrShared;
    } else if (shared == PTHREAD_PROCESS_PRIVATE) {
        *attr &= ~kMutexAttrShared;
    } else {
        return kInvalid;
    }
    return 0;
}

int pthread_mutex_init(pthread_mutex_t* mutex, const pthread_mutexattr_t* attr) {
    int type = PTHREAD_MUTEX_DEFAULT;
    if (attr) {
        if (pthread_mutexattr_gettype(attr, &type) != 0 || type > PTHREAD_MUTEX_ERRORCHECK) {
            return kInvalid;
        }
        if (*attr & ~kMutexAttrTypeMask) return kNotSupported;
    }
    *mutex = {};
    mutex->__private[0] = type << kMutexTypeShift;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t* mutex) {
    if (mutex->__private[0] == kDestroyed) return kInvalid;
    if (std::atomic_ref(mutex->__private[1]).load(std::memory_order_relaxed)) return kBusy;
    mutex->__private[0] = kDestroyed;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t* mutex) {
    return mutex_lock(mutex, false);
}

int pthread_mutex_trylock(pthread_mutex_t* mutex) {
    return mutex_lock(mutex, true);
}

int pthread_mutex_clocklock(pthread_mutex_t* mutex, int clock, const bionic_timespec* deadline) {
    if (!bionic::supported_clock(clock)) return kInvalid;
    return mutex_lock(mutex, false, clock, deadline);
}

int pthread_mutex_timedlock(pthread_mutex_t* mutex, const bionic_timespec* deadline) {
    return pthread_mutex_clocklock(mutex, CLOCK_REALTIME, deadline);
}

int pthread_mutex_timedlock_monotonic_np(pthread_mutex_t* mutex,
                                         const bionic_timespec* deadline) {
    return pthread_mutex_clocklock(mutex, CLOCK_MONOTONIC, deadline);
}

int pthread_mutex_unlock(pthread_mutex_t* mutex) {
    if (mutex->__private[0] == kDestroyed) return kInvalid;
    auto& owner_word = mutex->__private[1];
    std::atomic_ref owner(owner_word);
    if (owner.load(std::memory_order_relaxed) != static_cast<int32_t>(GetCurrentThreadId())) {
        return kPermissionDenied;
    }
    if (--mutex->__private[2] == 0) {
        owner.store(0, std::memory_order_release);
        WakeWord(&owner_word, false);
    }
    return 0;
}

int pthread_condattr_init(pthread_condattr_t* attr) {
    *attr = 0;
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t* attr) {
    *attr = kDestroyed;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t* attr, int* clock) {
    if (*attr & ~int64_t{3}) return kInvalid;
    *clock = *attr & kCondMonotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t* attr, int clock) {
    if ((*attr & ~int64_t{3}) || !bionic::supported_clock(clock)) return kInvalid;
    *attr = (*attr & ~kCondMonotonic) | (clock == CLOCK_MONOTONIC ? kCondMonotonic : 0);
    return 0;
}

int pthread_condattr_getpshared(const pthread_condattr_t* attr, int* shared) {
    if (*attr & ~int64_t{3}) return kInvalid;
    *shared = *attr & kCondShared ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t* attr, int shared) {
    if ((*attr & ~int64_t{3}) ||
        (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)) return kInvalid;
    *attr = (*attr & ~kCondShared) | shared;
    return 0;
}

int pthread_cond_init(pthread_cond_t* cond, const pthread_condattr_t* attr) {
    if (attr && (*attr & ~int64_t{3})) return kInvalid;
    if (attr && (*attr & kCondShared)) return kNotSupported;
    *cond = {};
    if (attr) cond->__private[0] = static_cast<int32_t>(*attr);
    return 0;
}

int pthread_cond_destroy(pthread_cond_t* cond) {
    if (cond->__private[0] == kDestroyed) return kInvalid;
    if (std::atomic_ref(cond->__private[2]).load(std::memory_order_relaxed)) return kBusy;
    cond->__private[0] = kDestroyed;
    return 0;
}

int pthread_cond_clockwait(pthread_cond_t* cond, pthread_mutex_t* mutex, int clock,
                            const bionic_timespec* deadline) {
    if (cond->__private[0] == kDestroyed || !bionic::supported_clock(clock) ||
        !bionic::valid_deadline(deadline)) return kInvalid;
    auto& sequence = cond->__private[1];
    std::atomic_ref current(sequence);
    std::atomic_ref waiters(cond->__private[2]);
    auto expected = current.load(std::memory_order_relaxed);
    waiters.fetch_add(1, std::memory_order_relaxed);
    const int error = pthread_mutex_unlock(mutex);
    int result = 0;
    if (error == 0) {
        while (current.load(std::memory_order_relaxed) == expected) {
            const DWORD timeout = bionic::wait_milliseconds(clock, deadline);
            if (timeout == 0) {
                result = kTimedOut;
                break;
            }
            const int wait = WaitWord(&sequence, static_cast<uint32_t>(expected), timeout);
            if (wait == 0) break;
            if (wait < 0) {
                result = kInvalid;
                break;
            }
        }
    }
    waiters.fetch_sub(1, std::memory_order_relaxed);
    if (error != 0) return error;
    const int relocked = pthread_mutex_lock(mutex);
    return relocked == 0 ? result : relocked;
}

int pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
    return pthread_cond_clockwait(cond, mutex, CLOCK_REALTIME, nullptr);
}

int pthread_cond_timedwait(pthread_cond_t* cond, pthread_mutex_t* mutex,
                           const bionic_timespec* deadline) {
    const int clock = cond->__private[0] & kCondMonotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME;
    return pthread_cond_clockwait(cond, mutex, clock, deadline);
}

int pthread_cond_timedwait_monotonic_np(pthread_cond_t* cond, pthread_mutex_t* mutex,
                                        const bionic_timespec* deadline) {
    return pthread_cond_clockwait(cond, mutex, CLOCK_MONOTONIC, deadline);
}

int pthread_cond_signal(pthread_cond_t* cond) {
    if (cond->__private[0] == kDestroyed) return kInvalid;
    auto& sequence = cond->__private[1];
    std::atomic_ref(sequence).fetch_add(1, std::memory_order_relaxed);
    WakeWord(&sequence, false);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t* cond) {
    if (cond->__private[0] == kDestroyed) return kInvalid;
    auto& sequence = cond->__private[1];
    std::atomic_ref(sequence).fetch_add(1, std::memory_order_relaxed);
    WakeWord(&sequence, true);
    return 0;
}

int pthread_once(pthread_once_t* once, void (BIONIC_CALL *init_routine)(void)) {
    if (!once || !init_routine) return kInvalid;
    constexpr int kPending = 0;
    constexpr int kRunning = 1;
    constexpr int kComplete = 2;
    std::atomic_ref state(*once);
    for (;;) {
        int expected = kPending;
        if (state.compare_exchange_strong(expected, kRunning, std::memory_order_acq_rel)) {
            try {
                if (!winand_invoke_guest_callback(init_routine)) {
                    state.store(kPending, std::memory_order_release);
                    WakeWord(once, true);
                    return kInvalid;
                }
            } catch (...) {
                state.store(kPending, std::memory_order_release);
                WakeWord(once, true);
                throw;
            }
            state.store(kComplete, std::memory_order_release);
            WakeWord(once, true);
            return 0;
        }
        if (expected == kComplete) return 0;
        if (expected != kRunning) return kInvalid;
        WaitWord(once, static_cast<uint32_t>(expected), INFINITE);
    }
}

int pthread_barrierattr_init(pthread_barrierattr_t* attr) {
    *attr = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_barrierattr_destroy(pthread_barrierattr_t* attr) {
    *attr = kDestroyed;
    return 0;
}

int pthread_barrierattr_getpshared(const pthread_barrierattr_t* attr, int* shared) {
    if (*attr == kDestroyed) return kInvalid;
    *shared = *attr;
    return 0;
}

int pthread_barrierattr_setpshared(pthread_barrierattr_t* attr, int shared) {
    if (*attr == kDestroyed ||
        (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)) return kInvalid;
    *attr = shared;
    return 0;
}

int pthread_barrier_init(pthread_barrier_t* barrier, const pthread_barrierattr_t* attr,
                         unsigned count) {
    if (count == 0 || (attr && *attr == kDestroyed)) return kInvalid;
    if (attr && *attr == PTHREAD_PROCESS_SHARED) return kNotSupported;
    *barrier = {};
    barrier->__private[0] = count;
    return 0;
}

int pthread_barrier_destroy(pthread_barrier_t* barrier) {
    auto& count = barrier->__private[0];
    if (count == 0) return kInvalid;
    std::atomic_ref state(barrier->__private[1]);
    if ((static_cast<uint64_t>(state.load(std::memory_order_acquire)) >> 32) != 0)
        return kBusy;
    std::atomic_ref active(barrier->__private[2]);
    // A completed round can still have threads returning from the futex wait.
    while (active.load(std::memory_order_acquire) != 0) Sleep(0);
    count = 0;
    return 0;
}

int pthread_barrier_wait(pthread_barrier_t* barrier) {
    const auto count = static_cast<uint32_t>(barrier->__private[0]);
    if (count == 0) return kInvalid;

    // Commit the generation and arrival count together so a returning thread
    // can enter the next round without waiting for every prior caller to return.
    // The futex compares the low word. Put the generation there, since the
    // arrival count can already match again by the time a waiter tries to park.
    auto& state_word = barrier->__private[1];
    std::atomic_ref state(state_word);
    std::atomic_ref active(barrier->__private[2]);
    active.fetch_add(1, std::memory_order_relaxed);

    auto previous = state.load(std::memory_order_relaxed);
    uint32_t generation;
    bool last;
    do {
        const auto bits = static_cast<uint64_t>(previous);
        generation = static_cast<uint32_t>(bits);
        const auto arrivals = static_cast<uint32_t>(bits >> 32) + 1;
        last = arrivals == count;
        const auto next_generation = last ? generation + 1 : generation;
        const auto next = (static_cast<uint64_t>(last ? 0 : arrivals) << 32) |
                          next_generation;
        if (state.compare_exchange_weak(previous, std::bit_cast<int64_t>(next),
                                        std::memory_order_acq_rel,
                                        std::memory_order_relaxed)) break;
    } while (true);

    if (last) {
        WakeWord(&state_word, true);
    } else {
        while (static_cast<uint32_t>(state.load(std::memory_order_acquire)) == generation)
            WaitWord(&state_word, generation, INFINITE);
    }
    active.fetch_sub(1, std::memory_order_release);
    return last ? PTHREAD_BARRIER_SERIAL_THREAD : 0;
}

int pthread_spin_init(pthread_spinlock_t* lock, int shared) {
    if (shared == PTHREAD_PROCESS_SHARED) return kNotSupported;
    if (shared != PTHREAD_PROCESS_PRIVATE) return kInvalid;
    lock->__private = 0;
    return 0;
}

int pthread_spin_destroy(pthread_spinlock_t* lock) {
    int64_t expected = 0;
    if (std::atomic_ref(lock->__private).compare_exchange_strong(expected, kDestroyed)) return 0;
    return expected == kDestroyed ? kInvalid : kBusy;
}

int pthread_spin_trylock(pthread_spinlock_t* lock) {
    int64_t expected = 0;
    if (std::atomic_ref(lock->__private).compare_exchange_strong(
            expected, 1, std::memory_order_acquire, std::memory_order_relaxed)) return 0;
    return expected == kDestroyed ? kInvalid : kBusy;
}

int pthread_spin_lock(pthread_spinlock_t* lock) {
    for (;;) {
        for (int attempt = 0; attempt < 64; ++attempt) {
            const int error = pthread_spin_trylock(lock);
            if (error != kBusy) return error;
            YieldProcessor();
        }
        int64_t locked = 1;
        WaitWord(&lock->__private, static_cast<uint32_t>(locked), INFINITE);
    }
}

int pthread_spin_unlock(pthread_spinlock_t* lock) {
    int64_t expected = 1;
    if (!std::atomic_ref(lock->__private).compare_exchange_strong(
            expected, 0, std::memory_order_release, std::memory_order_relaxed)) {
        return expected == kDestroyed ? kInvalid : kPermissionDenied;
    }
    WakeWord(&lock->__private, false);
    return 0;
}
