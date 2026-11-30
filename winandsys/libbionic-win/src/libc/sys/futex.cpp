#include "futex.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <list>
#include <mutex>
#include <new>

#include "libc/linux/futex.h"
#include "libc/time.h"
#include "libc/errno.h"

namespace {

struct Waiter {
    const uint32_t* address;
    uint32_t bitset;
    bool ready = false;
    std::condition_variable changed;
};

std::mutex mutex;
std::list<Waiter*> waiters;

int fail(int error) {
    errno = error;
    return -1;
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
                waiter->changed.notify_one();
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
            waiter->changed.notify_one();
            ++woken;
        }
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
        std::unique_lock lock(mutex);
        if (std::atomic_ref<uint32_t>(*address).load(std::memory_order_relaxed) != value)
            return fail(11);
        if (timeout && limit <= steady_clock::now()) return fail(110);
        Waiter waiter{address, bits, false, {}};
        const auto entry = waiters.insert(waiters.end(), &waiter);
        const auto ready = [&] { return waiter.ready; };
        bool woken = true;
        if (!timeout || limit == steady_clock::time_point::max()) waiter.changed.wait(lock, ready);
        else woken = waiter.changed.wait_until(lock, limit, ready);
        waiters.erase(entry);
        return woken ? 0 : fail(110);
    } catch (const std::bad_alloc&) {
        return fail(12);
    }
}
