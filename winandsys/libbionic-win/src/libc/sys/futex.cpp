#include "futex.h"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <mutex>
#include <new>
#include <vector>

#include "libc/linux/futex.h"
#include "libc/time.h"
#include "libc/errno.h"

namespace {

struct Waiter {
    const uint32_t* address;
    uint32_t bitset;
    bool ready = false;
    // Auto-reset event, signaled by WAKE. An event latches: SetEvent
    // before the waiter actually waits is not lost, unlike a bare
    // condition-variable notify (the predicate protocol is retained
    // as well, but the latch removes the entire lost-notify class).
    HANDLE wake_event = nullptr;
};

std::mutex mutex;
// Plain vector, not std::list: the Debug CRT's list iterator orphan
// machinery (_Orphan_me_locked) was implicated in intermittent futex
// hangs (threads parked inside guest_futex list operations). Waiter
// counts are small; linear scans are fine and carry no debug-iterator
// locks or invalidation checks.
std::vector<Waiter*> waiters;

int fail(int error) {
    errno = error;
    return -1;
}

bool futex_trace() {
    static const bool enabled = ::GetEnvironmentVariableW(L"WINAND_FUTEX_TRACE", nullptr, 0) != 0;
    return enabled;
}

bool valid_time(const bionic_timespec& value) {
    return value.tv_sec >= 0 && value.tv_nsec >= 0 && value.tv_nsec < 1000000000;
}

} // namespace

int guest_futex(uint32_t* address, int operation, uint32_t value,
                uintptr_t timeout_or_count, uint32_t* target, uint32_t bits) {
    if (!address) return fail(14);
    if (reinterpret_cast<uintptr_t>(address) % alignof(uint32_t)) return fail(22);
    const bool realtime = (operation & FUTEX_CLOCK_REALTIME) != 0;
    const int command = operation & ~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
    if (realtime && command != FUTEX_WAIT_BITSET) return fail(38);
    if (command == FUTEX_WAKE || command == FUTEX_WAIT) bits = FUTEX_BITSET_MATCH_ANY;
    if (command == FUTEX_REQUEUE || command == FUTEX_CMP_REQUEUE) {
        const auto count = static_cast<uint32_t>(timeout_or_count);
        if (!target) return fail(14);
        if (reinterpret_cast<uintptr_t>(target) % alignof(uint32_t) ||
            value > INT32_MAX || count > INT32_MAX) return fail(22);
        std::lock_guard lock(mutex);
        if (command == FUTEX_CMP_REQUEUE &&
            std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed) != bits)
            return fail(11);
        uint32_t woken = 0;
        uint32_t moved = 0;
        for (auto* waiter : waiters) {
            if (waiter->address != address || waiter->ready) continue;
            if (woken < value) {
                waiter->ready = true;
                if (waiter->wake_event) SetEvent(waiter->wake_event);
                ++woken;
            } else if (moved < count) {
                waiter->address = target;
                ++moved;
            } else {
                break;
            }
        }
        return static_cast<int>(woken + moved);
    }
    if (!bits && (command == FUTEX_WAIT_BITSET || command == FUTEX_WAKE_BITSET))
        return fail(22);

    if (command == FUTEX_WAKE || command == FUTEX_WAKE_BITSET) {
        if (value > INT32_MAX) return fail(22);
        std::lock_guard lock(mutex);
        uint32_t woken = 0;
        for (auto* waiter : waiters) {
            if (woken == value) break;
            if (waiter->address != address || waiter->ready || !(waiter->bitset & bits)) continue;
            waiter->ready = true;
            if (waiter->wake_event) SetEvent(waiter->wake_event);
            ++woken;
        }
        if (futex_trace())
            std::fprintf(stderr, "[WinAnd futex] WAKE tid=%lu addr=%p val=%u cur=%u bitset=%#x -> woken=%u\n",
                         ::GetCurrentThreadId(), static_cast<const void*>(address), value,
                         std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed), bits, woken);
        return static_cast<int>(woken);
    }
    if (command != FUTEX_WAIT && command != FUTEX_WAIT_BITSET) return fail(38);
    const auto* timeout = reinterpret_cast<const bionic_timespec*>(timeout_or_count);
    if (timeout && !valid_time(*timeout)) return fail(22);

    using namespace std::chrono;
    auto limit = steady_clock::time_point::max();
    if (timeout) {
        auto delta = *timeout;
        if (command == FUTEX_WAIT_BITSET) {
            bionic_timespec now{};
            if (clock_gettime(realtime ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now) < 0) return -1;
            delta.tv_sec -= now.tv_sec;
            delta.tv_nsec -= now.tv_nsec;
            if (delta.tv_nsec < 0) {
                --delta.tv_sec;
                delta.tv_nsec += 1000000000;
            }
        }
        const auto now = steady_clock::now();
        if (delta.tv_sec < 0) limit = now;
        else if (delta.tv_sec < duration_cast<seconds>(limit - now).count())
            limit = now + seconds(delta.tv_sec) + nanoseconds(delta.tv_nsec);
    }

    try {
        Waiter waiter{address, bits, false, nullptr};
        waiter.wake_event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!waiter.wake_event) return fail(5);
        struct EventGuard {
            HANDLE value;
            ~EventGuard() { if (value) ::CloseHandle(value); }
        } event_guard{waiter.wake_event};
        bool woken = false;
        {
            std::lock_guard lock(mutex);
            if (futex_trace())
                std::fprintf(stderr, "[WinAnd futex] WAIT tid=%lu addr=%p val=%u bitset=%#x cur=%u\n",
                             ::GetCurrentThreadId(), static_cast<const void*>(address), value, bits,
                             std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed));
            if (std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed) != value)
                return fail(11);
            if (timeout && limit <= steady_clock::now()) return fail(110);
            waiters.push_back(&waiter);
        }
        // Park on the latching event without holding the queue mutex.
        // WAKE sets `ready` (under the mutex) and signals the event;
        // because the event latches, a wake landing anywhere between
        // the value check above and the wait below is delivered.
        for (;;) {
            DWORD wait_ms = INFINITE;
            if (timeout && limit != steady_clock::time_point::max()) {
                const auto now = steady_clock::now();
                if (limit <= now) break;
                const auto remaining = duration_cast<milliseconds>(limit - now);
                wait_ms = static_cast<DWORD>((std::min)(remaining.count() + 1,
                                                        static_cast<long long>(INFINITE - 1)));
            }
            const DWORD result = ::WaitForSingleObject(waiter.wake_event, wait_ms);
            {
                std::lock_guard lock(mutex);
                if (waiter.ready) { woken = true; break; }
                if (std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed) != value) {
                    woken = true;
                    break;
                }
            }
            if (result == WAIT_TIMEOUT) break;
            if (result != WAIT_OBJECT_0) break;
        }
        {
            std::lock_guard lock(mutex);
            for (auto it = waiters.begin(); it != waiters.end(); ++it) {
                if (*it == &waiter) {
                    waiters.erase(it);
                    break;
                }
            }
            if (!woken && waiter.ready) woken = true;
        }
        return woken ? 0 : fail(110);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}
