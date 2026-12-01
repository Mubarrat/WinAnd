#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>

namespace winand::devtools {

// Client requests retain their sequence numbers. The broker owns the outbound
// namespace, including reverse requests issued by LLDB (e.g. runInTerminal).
class LldbRouter {
public:
    static uint32_t Sequence(double value) {
        if (!(value >= 0 && value <= UINT32_MAX && std::floor(value) == value))
            throw std::runtime_error("Invalid DAP sequence number");
        return static_cast<uint32_t>(value);
    }
    uint32_t Next() {
        if (sequence_ == UINT32_MAX) throw std::runtime_error("DAP sequence space exhausted");
        return ++sequence_;
    }
    uint32_t Reverse(uint32_t child) {
        if (reverse_.size() >= 256) throw std::runtime_error("Too many pending LLDB reverse requests");
        const auto id = Next();
        reverse_.emplace(id, child);
        return id;
    }
    uint32_t Reply(uint32_t client) {
        const auto found = reverse_.find(client);
        if (found == reverse_.end()) throw std::runtime_error("Unknown LLDB reverse request response");
        const auto id = found->second;
        reverse_.erase(found);
        return id;
    }
private:
    uint32_t sequence_ = 0;
    std::map<uint32_t, uint32_t> reverse_;
};

} // namespace winand::devtools
