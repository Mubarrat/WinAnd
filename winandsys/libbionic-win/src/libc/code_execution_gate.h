#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace bionic::libc {

// Counts acquired leases and serializes first-entry admission against
// generation retirement. A dormant lease pins storage but cannot start after
// the gate closes.
class CodeExecutionGate {
public:
    bool acquire(uint64_t& generation) noexcept {
        const uint64_t observed_generation =
            generation_.load(std::memory_order_acquire);
        auto observed = state_.load(std::memory_order_acquire);
        for (;;) {
            if (observed & (closed_bit | pending_write_bit)) return false;
            if ((observed & count_mask) == count_mask) return false;
            if (state_.compare_exchange_weak(observed, observed + 1,
                    std::memory_order_acquire, std::memory_order_relaxed)) {
                if (generation_.load(std::memory_order_acquire) != observed_generation) {
                    release();
                    return false;
                }
                generation = observed_generation;
                return true;
            }
        }
    }

    // A call dispatched from an already leased generation is part of that
    // in-flight execution. It may extend the lease across a closed gate only
    // when it keeps the same gate epoch; external entry remains rejected.
    bool acquire_nested(uint64_t expected_generation,
                        uint64_t& generation) noexcept {
        if (generation_.load(std::memory_order_acquire) != expected_generation)
            return false;
        auto observed = state_.load(std::memory_order_acquire);
        for (;;) {
            if ((observed & count_mask) == count_mask) return false;
            if (state_.compare_exchange_weak(observed, observed + 1,
                    std::memory_order_acquire, std::memory_order_relaxed)) {
                if (generation_.load(std::memory_order_acquire) != expected_generation) {
                    release();
                    return false;
                }
                generation = expected_generation;
                return true;
            }
        }
    }

    // A no-op compare/exchange is an atomic admission point relative to the
    // invalidator's fetch_or(closed_bit). If this wins, the lease was admitted
    // before retirement and its existing count keeps the shadow alive. If the
    // close wins, the dormant lease cannot become an execution.
    bool admit_entry(uint64_t expected_generation) noexcept {
        auto observed = state_.load(std::memory_order_acquire);
        for (;;) {
            if (observed & (closed_bit | pending_write_bit)) return false;
            if (generation_.load(std::memory_order_acquire) != expected_generation)
                return false;
            if (state_.compare_exchange_weak(observed, observed,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                // The epoch may have changed between the first read and the
                // admission CAS if retirement closed and reopened the gate.
                return generation_.load(std::memory_order_acquire) ==
                    expected_generation;
            }
        }
    }

    // Called only after a successful source-generation update while the gate
    // remains closed. Existing leases retain the prior epoch and cannot enter.
    void advance_generation() noexcept {
        generation_.fetch_add(1, std::memory_order_release);
    }

    void release() noexcept {
        const auto previous = state_.fetch_sub(1, std::memory_order_release);
        if ((previous & count_mask) == 1 && (previous & closed_bit))
            state_.notify_all();
    }

    bool close_and_wait() noexcept {
        const auto previous = state_.fetch_or(closed_bit, std::memory_order_acq_rel);
        const bool owner = !(previous & closed_bit);
        auto observed = state_.load(std::memory_order_acquire);
        while (observed & count_mask) {
            state_.wait(observed, std::memory_order_acquire);
            observed = state_.load(std::memory_order_acquire);
        }
        return owner;
    }

    void wait_for_executions() noexcept {
        auto observed = state_.load(std::memory_order_acquire);
        while (observed & count_mask) {
            state_.wait(observed, std::memory_order_acquire);
            observed = state_.load(std::memory_order_acquire);
        }
    }

    void wait_until_open() noexcept {
        auto observed = state_.load(std::memory_order_acquire);
        while (observed & closed_bit) {
            state_.wait(observed, std::memory_order_acquire);
            observed = state_.load(std::memory_order_acquire);
        }
    }

    bool close_and_preserve_active() noexcept {
        const auto previous = state_.fetch_or(closed_bit, std::memory_order_acq_rel);
        return !(previous & closed_bit);
    }

    bool is_closed() const noexcept {
        return (state_.load(std::memory_order_acquire) & closed_bit) != 0;
    }

    void mark_pending_write_fault() noexcept {
        state_.fetch_or(pending_write_bit, std::memory_order_acq_rel);
    }

    bool has_pending_write_fault() const noexcept {
        return (state_.load(std::memory_order_acquire) & pending_write_bit) != 0;
    }

    uint64_t current_generation() const noexcept {
        return generation_.load(std::memory_order_acquire);
    }

    std::mutex& retirement_mutex() noexcept { return retirement_mutex_; }

    void clear_pending_write_fault() noexcept {
        state_.fetch_and(~pending_write_bit, std::memory_order_release);
    }

    void reopen() noexcept {
        // A fault-triggered invalidation can reopen admission while older
        // immutable-shadow leases are still active. Preserve their count so
        // each owner's later release remains balanced.
        state_.fetch_and(count_mask | pending_write_bit, std::memory_order_release);
        state_.notify_all();
    }

private:
    static constexpr uint64_t closed_bit = uint64_t{1} << 63;
    static constexpr uint64_t pending_write_bit = uint64_t{1} << 62;
    static constexpr uint64_t count_mask = pending_write_bit - 1;
    std::atomic<uint64_t> state_{0};
    std::atomic<uint64_t> generation_{1};
    std::mutex retirement_mutex_;
};

} // namespace bionic::libc
