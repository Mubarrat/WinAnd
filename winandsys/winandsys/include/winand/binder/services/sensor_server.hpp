#pragma once

#include "winand/binder/parcel.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

// The host currently has no Android sensor devices. This legacy native Binder
// interface therefore exposes empty sensor lists and disabled injection.
class BuiltinSensorServer final {
public:
    static constexpr auto descriptor = "android.gui.SensorServer";

    static bool Reply(uint32_t code, std::span<const std::byte> parcel,
                      std::vector<std::byte>& result);
};

} // namespace winand::ipc::binder
