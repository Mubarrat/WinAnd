#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

class BuiltinInputMethodManager final {
public:
    static bool Reply(uint32_t code, std::span<const std::byte> parcel,
                      std::vector<std::byte>& result);
};

} // namespace winand::ipc::binder
