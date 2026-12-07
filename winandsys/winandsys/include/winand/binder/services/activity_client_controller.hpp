#pragma once

#include "winand/binder/aidl_service.hpp"

namespace winand::ipc::binder {

class BuiltinActivityClientController final : public AidlService<
    BuiltinActivityClientController, "android.app.IActivityClientController"> {
public:
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
