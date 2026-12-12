#pragma once

#include "winand/binder/aidl_service.hpp"

namespace winand::ipc::binder {

class BuiltinActivityClientController final : public AidlService<
    BuiltinActivityClientController, "android.app.IActivityClientController"> {
public:
    static bool SetTaskDescription(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<48, &BuiltinActivityClientController::SetTaskDescription>>{};
};

} // namespace winand::ipc::binder
