#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace winand::ipc::binder {

class BuiltinActivityTaskManager final : public AidlService<
    BuiltinActivityTaskManager, "android.app.IActivityTaskManager"> {
    using Base = AidlService<BuiltinActivityTaskManager,
                             "android.app.IActivityTaskManager">;

public:
    static bool ReplyWithController(uint32_t code, std::span<const std::byte> parcel,
                                    uint32_t controller_handle,
                                    std::vector<std::byte>& result,
                                    uint64_t& data_size, uint64_t& offsets_size,
                                    uint64_t& offsets_offset);
};

} // namespace winand::ipc::binder
