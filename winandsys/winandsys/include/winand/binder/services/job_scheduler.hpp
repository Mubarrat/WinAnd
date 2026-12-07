#pragma once

#include "winand/binder/aidl_service.hpp"

namespace winand::ipc::binder {

class BuiltinJobScheduler final : public AidlService<
    BuiltinJobScheduler, "android.app.job.IJobScheduler"> {
public:
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
