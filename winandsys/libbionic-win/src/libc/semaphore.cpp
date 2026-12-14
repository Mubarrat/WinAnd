#include "libc/semaphore.h"
#include "libc/sys/futex.h"
#include "libc/time/clock.h"

#include <atomic>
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
        if (WaitWord(&sem->count, previous, timeout) < 0) return fail(22);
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
    WakeWord(&sem->count, false);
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
