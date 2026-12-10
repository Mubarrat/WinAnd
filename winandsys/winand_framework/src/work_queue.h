#pragma once

#include <cstddef>
#include <deque>
#include <utility>

namespace winand::framework {

// The owner serializes access to this queue. Consecutive coalescible items may
// replace one another; all other items retain FIFO order and a fixed capacity.
template<class Item>
class BoundedCoalescingQueue final {
public:
    explicit BoundedCoalescingQueue(std::size_t capacity) noexcept
        : capacity_(capacity) {}

    template<class IsCoalescible>
    bool Push(Item item, IsCoalescible&& is_coalescible) {
        if (is_coalescible(item) && !items_.empty() && is_coalescible(items_.back())) {
            items_.back() = std::move(item);
            return true;
        }
        if (items_.size() >= capacity_) return false;
        items_.push_back(std::move(item));
        return true;
    }

    bool empty() const noexcept { return items_.empty(); }
    std::size_t size() const noexcept { return items_.size(); }

    std::deque<Item> TakeAll() {
        std::deque<Item> result;
        result.swap(items_);
        return result;
    }

private:
    std::size_t capacity_;
    std::deque<Item> items_;
};

// Protected by the owning work queue's mutex. Repeated frame requests collapse
// to one render wakeup while a request posted after Consume remains observable.
class PendingFrameRequest final {
public:
    void Request() noexcept { pending_ = true; }
    bool pending() const noexcept { return pending_; }
    bool Consume() noexcept {
        const bool result = pending_;
        pending_ = false;
        return result;
    }

private:
    bool pending_ = false;
};

} // namespace winand::framework
