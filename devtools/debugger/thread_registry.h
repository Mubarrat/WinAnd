#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <cmath>

namespace winand::devtools {

enum class DebugBackend { Native, Java };
struct DebugThread { DebugBackend backend; uint64_t id; };

// DAP IDs are session-local signed 31-bit positive integers, not OS thread IDs
// or JDWP object IDs. Never reuse a retired handle in the same DAP connection.
class ReferenceIds {
public:
    double Allocate() {
        if (next_ > 0x7fffffff) throw std::runtime_error("DAP reference space exhausted.");
        return static_cast<double>(next_++);
    }
private:
    uint32_t next_ = 1;
};

class ThreadRegistry {
public:
    double Register(DebugBackend backend, uint64_t raw) {
        if (!raw) throw std::runtime_error("Invalid debugger thread identity.");
        const auto key = std::make_pair(backend, raw);
        if (const auto found = ids_.find(key); found != ids_.end()) return found->second;
        const auto id = allocator_.Allocate();
        ids_.emplace(key,id); threads_.emplace(id,DebugThread{backend,raw});
        return id;
    }
    std::optional<DebugThread> Lookup(double id) const {
        if (!(id >= 1 && id <= 0x7fffffff && std::floor(id) == id)) return {};
        if (const auto found = threads_.find(id); found != threads_.end()) return found->second;
        return {};
    }
    void Remove(DebugBackend backend, uint64_t raw) {
        const auto found = ids_.find({backend,raw});
        if (found != ids_.end()) { threads_.erase(found->second); ids_.erase(found); }
    }
    template<class Range> void Refresh(DebugBackend backend, const Range& active) {
        std::set<uint64_t> seen;
        for (auto raw : active) { seen.insert(raw); Register(backend,raw); }
        for (auto it = ids_.begin(); it != ids_.end();) {
            if (it->first.first == backend && !seen.count(it->first.second)) {
                threads_.erase(it->second); it = ids_.erase(it);
            } else ++it;
        }
    }
    void Clear(DebugBackend backend) { Refresh(backend,std::set<uint64_t>{}); }
private:
    ReferenceIds allocator_;
    std::map<std::pair<DebugBackend,uint64_t>,double> ids_;
    std::map<double,DebugThread> threads_;
};

} // namespace winand::devtools
