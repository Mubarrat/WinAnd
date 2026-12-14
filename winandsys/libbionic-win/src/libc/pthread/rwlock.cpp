#include "libc/pthread.h"
#include "libc/time/clock.h"
#include "libc/sys/futex.h"

#include <Windows.h>
#include <atomic>
// Must come last: it #undefs errno and redefines it to the guest TLS slot.
#include "libc/errno.h"

namespace {

// Single guest_futex queue (see pthread/sync.cpp): returns 0=woken,
// 1=timeout/value-changed, -1=error.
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

constexpr int kInvalid = 22;
constexpr int kBusy = 16;
constexpr int kAgain = 11;
constexpr int kDeadlock = 35;
constexpr int kNotSupported = 95;
constexpr int kPermission = 1;
constexpr int kTimedOut = 110;
constexpr int32_t kDestroyed = -1;
constexpr uint32_t kReaders = 0xffff;
constexpr uint32_t kWaitingWriters = 0x7fff0000;
constexpr uint32_t kOneWaitingWriter = 0x10000;
constexpr uint32_t kWriter = 0x80000000;
constexpr int64_t kSharedAttr = 1;
constexpr int64_t kWriterAttr = 2;

int acquire(pthread_rwlock_t* lock, bool write, bool try_only, int clock = CLOCK_REALTIME,
            const bionic_timespec* deadline = nullptr) {
    if (lock->__private[2] == kDestroyed || !bionic::supported_clock(clock)) return kInvalid;
    auto& state_word = lock->__private[0];
    std::atomic_ref state(state_word);
    std::atomic_ref owner(lock->__private[1]);
    const auto self = static_cast<int32_t>(GetCurrentThreadId());
    const bool prefer_writer = lock->__private[2] == PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP;
    bool queued = false;
    auto expected = state.load(std::memory_order_relaxed);
    for (;;) {
        const auto bits = static_cast<uint32_t>(expected);
        const auto blockers = write ? kWriter | kReaders :
                              kWriter | (prefer_writer ? kWaitingWriters : 0);
        const bool blocked = (bits & blockers) ||
                             (write && try_only && (bits & kWaitingWriters));
        if (!blocked) {
            if (!write && (bits & kReaders) == kReaders) return kAgain;
            const auto next = write ? ((bits - (queued ? kOneWaitingWriter : 0)) | kWriter) :
                                      bits + 1;
            if (state.compare_exchange_weak(expected, static_cast<int32_t>(next),
                                            std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
                if (write) owner.store(self, std::memory_order_relaxed);
                return 0;
            }
            continue;
        }
        if (try_only) return kBusy;
        if (!queued && (bits & kWriter) && owner.load(std::memory_order_relaxed) == self) {
            return kDeadlock;
        }
        const bool valid = bionic::valid_deadline(deadline);
        const DWORD timeout = valid ? bionic::wait_milliseconds(clock, deadline) : 0;
        if (timeout == 0) {
            if (queued) {
                state.fetch_sub(static_cast<int32_t>(kOneWaitingWriter), std::memory_order_relaxed);
                WakeWord(&state_word, true);
            }
            return valid ? kTimedOut : kInvalid;
        }
        if (write && !queued) {
            if ((bits & kWaitingWriters) == kWaitingWriters) return kAgain;
            const auto next = static_cast<int32_t>(bits + kOneWaitingWriter);
            if (state.compare_exchange_weak(expected, next, std::memory_order_relaxed)) {
                queued = true;
                expected = next;
            }
            continue;
        }
        if (WaitWord(&state_word, static_cast<uint32_t>(expected), timeout) < 0) {
            if (queued) {
                state.fetch_sub(static_cast<int32_t>(kOneWaitingWriter), std::memory_order_relaxed);
                WakeWord(&state_word, true);
            }
            return kInvalid;
        }
        expected = state.load(std::memory_order_relaxed);
    }
}

} // namespace

int pthread_rwlockattr_init(pthread_rwlockattr_t* attr) {
    *attr = 0;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t* attr) {
    *attr = kDestroyed;
    return 0;
}

int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t* attr, int* shared) {
    if (*attr & ~int64_t{3}) return kInvalid;
    *shared = static_cast<int>(*attr & kSharedAttr);
    return 0;
}

int pthread_rwlockattr_setpshared(pthread_rwlockattr_t* attr, int shared) {
    if ((*attr & ~int64_t{3}) ||
        (shared != PTHREAD_PROCESS_PRIVATE && shared != PTHREAD_PROCESS_SHARED)) return kInvalid;
    *attr = (*attr & ~kSharedAttr) | shared;
    return 0;
}

int pthread_rwlockattr_getkind_np(const pthread_rwlockattr_t* attr, int* kind) {
    if (*attr & ~int64_t{3}) return kInvalid;
    *kind = static_cast<int>((*attr & kWriterAttr) >> 1);
    return 0;
}

int pthread_rwlockattr_setkind_np(pthread_rwlockattr_t* attr, int kind) {
    if ((*attr & ~int64_t{3}) || (kind != PTHREAD_RWLOCK_PREFER_READER_NP &&
        kind != PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP)) return kInvalid;
    *attr = (*attr & ~kWriterAttr) | (static_cast<int64_t>(kind) << 1);
    return 0;
}

int pthread_rwlock_init(pthread_rwlock_t* lock, const pthread_rwlockattr_t* attr) {
    if (attr && (*attr & ~int64_t{3})) return kInvalid;
    if (attr && (*attr & kSharedAttr)) return kNotSupported;
    *lock = {};
    if (attr) lock->__private[2] = static_cast<int32_t>((*attr & kWriterAttr) >> 1);
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t* lock) {
    if (lock->__private[2] == kDestroyed) return kInvalid;
    if (std::atomic_ref(lock->__private[0]).load(std::memory_order_relaxed) != 0) return kBusy;
    lock->__private[2] = kDestroyed;
    return 0;
}

int pthread_rwlock_rdlock(pthread_rwlock_t* lock) {
    return acquire(lock, false, false);
}

int pthread_rwlock_wrlock(pthread_rwlock_t* lock) {
    return acquire(lock, true, false);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t* lock) {
    return acquire(lock, false, true);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t* lock) {
    return acquire(lock, true, true);
}

int pthread_rwlock_clockrdlock(pthread_rwlock_t* lock, int clock, const bionic_timespec* deadline) {
    return acquire(lock, false, false, clock, deadline);
}

int pthread_rwlock_clockwrlock(pthread_rwlock_t* lock, int clock, const bionic_timespec* deadline) {
    return acquire(lock, true, false, clock, deadline);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t* lock, const bionic_timespec* deadline) {
    return pthread_rwlock_clockrdlock(lock, CLOCK_REALTIME, deadline);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t* lock, const bionic_timespec* deadline) {
    return pthread_rwlock_clockwrlock(lock, CLOCK_REALTIME, deadline);
}

int pthread_rwlock_timedrdlock_monotonic_np(pthread_rwlock_t* lock, const bionic_timespec* deadline) {
    return pthread_rwlock_clockrdlock(lock, CLOCK_MONOTONIC, deadline);
}

int pthread_rwlock_timedwrlock_monotonic_np(pthread_rwlock_t* lock, const bionic_timespec* deadline) {
    return pthread_rwlock_clockwrlock(lock, CLOCK_MONOTONIC, deadline);
}

int pthread_rwlock_unlock(pthread_rwlock_t* lock) {
    if (lock->__private[2] == kDestroyed) return kInvalid;
    auto& state_word = lock->__private[0];
    std::atomic_ref state(state_word);
    auto expected = state.load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(expected) & kWriter) {
        std::atomic_ref owner(lock->__private[1]);
        if (owner.load(std::memory_order_relaxed) != static_cast<int32_t>(GetCurrentThreadId())) {
            return kPermission;
        }
        owner.store(0, std::memory_order_relaxed);
        state.fetch_and(static_cast<int32_t>(~kWriter), std::memory_order_release);
        WakeWord(&state_word, true);
        return 0;
    }
    for (;;) {
        const auto bits = static_cast<uint32_t>(expected);
        if (!(bits & kReaders)) return kPermission;
        if (state.compare_exchange_weak(expected, static_cast<int32_t>(bits - 1),
                                        std::memory_order_release, std::memory_order_relaxed)) {
            if ((bits & kReaders) == 1) WakeWord(&state_word, true);
            return 0;
        }
    }
}
