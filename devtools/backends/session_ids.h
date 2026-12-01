#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <utility>

namespace winand::devtools {

enum class IdKind { Thread, Frame, Variable, Breakpoint, Source };

// Disjoint positive 31-bit ranges. Managed allocation belongs exclusively to
// the JDWP worker; native allocation and lookup belong to the broker. Native LLDB ids are opaque and may
// collide with Java ids; never forward them directly to the IDE.
class SessionIds {
public:
    double Allocate() {
        if (next_managed_ > 0x7fffffff) throw std::runtime_error("WinAnd DAP id space exhausted");
        return double(next_managed_++);
    }
    static bool IsManaged(double id) noexcept {
        return id >= 0x40000000 && id <= 0x7fffffff && std::floor(id) == id;
    }
    double Native(IdKind kind, double raw) {
        if (!(raw >= 0 && raw <= 9007199254740991.0 && std::floor(raw) == raw))
            throw std::runtime_error("Invalid LLDB identity");
        if (!raw && kind == IdKind::Variable) return 0;
        const auto key = std::make_pair(kind, raw);
        if (const auto it = native_.find(key); it != native_.end()) return it->second;
        if (native_.size() >= 200000) throw std::runtime_error("Too many LLDB identities");
        if (next_native_ >= 0x40000000) throw std::runtime_error("Native DAP id space exhausted");
        const auto id = double(next_native_++);
        native_.emplace(key, id); reverse_.emplace(id, key);
        return id;
    }
    double Raw(IdKind kind, double id) const {
        if (!id && kind == IdKind::Variable) return 0;
        const auto it = reverse_.find(id);
        if (it == reverse_.end() || it->second.first != kind)
            throw std::runtime_error("Unknown or expired native debugger reference");
        return it->second.second;
    }
    void InvalidateFrames() {
        for (auto it = native_.begin(); it != native_.end();) {
            if (it->first.first == IdKind::Frame || it->first.first == IdKind::Variable) {
                reverse_.erase(it->second); it = native_.erase(it);
            } else ++it;
        }
    }
    void ClearNative() { native_.clear(); reverse_.clear(); }
private:
    uint32_t next_native_ = 1;
    uint32_t next_managed_ = 0x40000000;
    std::map<std::pair<IdKind,double>,double> native_;
    std::map<double,std::pair<IdKind,double>> reverse_;
};

} // namespace winand::devtools
