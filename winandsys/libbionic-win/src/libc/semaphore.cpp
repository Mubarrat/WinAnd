#include "libc/semaphore.h"
#include "libc/time/clock.h"

#include <atomic>
#include "libc/errno.h"

namespace {

static_assert(sizeof(sem_t) == 16 && alignof(sem_t) == 4);
constexpr unsigned kDestroyed = 0x80000000;

int fail(int error) {
    errno = error;
    return -1;
}

int acquire(sem_t* sem, bool try_only, int clock, const bionic_timespec* deadline) {
    std::atomic_ref count(sem->count);
    auto previous = count.load(std::memory_order_relaxed);
    for (;;) {
        if (previous == kDestroyed) return fail(22);
        if (previous != 0) {
            if (count.compare_exchange_weak(previous, previous - 1, std::memory_order_acquire,
                                            std::memory_order_relaxed)) return 0;
            continue;
        }
        if (try_only) return fail(11);
        if (!bionic::valid_deadline(deadline)) return fail(22);
        const DWORD timeout = bionic::wait_milliseconds(clock, deadline);
        if (timeout == 0) return fail(110);
        if (!WaitOnAddress(&sem->count, &previous, sizeof(previous), timeout) &&
            GetLastError() != ERROR_TIMEOUT) return fail(22);
        previous = count.load(std::memory_order_relaxed);
    }
}

} // namespace

int sem_init(sem_t* sem, int shared, unsigned int value) {
    if (value > SEM_VALUE_MAX) return fail(22);
    if (shared) return fail(38);
    *sem = {};
    sem->count = value;
    return 0;
}

int sem_destroy(sem_t* sem) {
    std::atomic_ref(sem->count).store(kDestroyed, std::memory_order_relaxed);
    return 0;
}

int sem_getvalue(sem_t* sem, int* value) {
    const auto count = std::atomic_ref(sem->count).load(std::memory_order_relaxed);
    if (count == kDestroyed) return fail(22);
    *value = static_cast<int>(count);
    return 0;
}

int sem_post(sem_t* sem) {
    std::atomic_ref count(sem->count);
    auto previous = count.load(std::memory_order_relaxed);
    do {
        if (previous == kDestroyed) return fail(22);
        if (previous == SEM_VALUE_MAX) return fail(75);
    } while (!count.compare_exchange_weak(previous, previous + 1, std::memory_order_release,
                                          std::memory_order_relaxed));
    WakeByAddressSingle(&sem->count);
    return 0;
}

int sem_wait(sem_t* sem) {
    return acquire(sem, false, CLOCK_REALTIME, nullptr);
}

int sem_trywait(sem_t* sem) {
    return acquire(sem, true, CLOCK_REALTIME, nullptr);
}

int sem_clockwait(sem_t* sem, int clock, const bionic_timespec* deadline) {
    if (!bionic::supported_clock(clock) || !deadline) return fail(22);
    return acquire(sem, false, clock, deadline);
}

int sem_timedwait(sem_t* sem, const bionic_timespec* deadline) {
    return sem_clockwait(sem, CLOCK_REALTIME, deadline);
}

int sem_timedwait_monotonic_np(sem_t* sem, const bionic_timespec* deadline) {
    return sem_clockwait(sem, CLOCK_MONOTONIC, deadline);
}

// Android's named semaphore entry points return ENOSYS.
sem_t* sem_open(const char*, int, ...) {
    fail(38);
    return SEM_FAILED;
}

int sem_close(sem_t*) {
    return fail(38);
}

int sem_unlink(const char*) {
    return fail(38);
}
