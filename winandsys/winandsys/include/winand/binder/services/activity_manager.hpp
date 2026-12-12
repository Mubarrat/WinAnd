#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

class BuiltinActivityManager final : public AidlService<
    BuiltinActivityManager, "android.app.IActivityManager"> {
public:
    static bool RegisterReceiverWithFeature(ParcelReader& reader,
        ParcelWriter& writer, std::vector<uint64_t>& binder_offsets);
    static bool GetContentProvider(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool GetIntentSender(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool GetHistoricalProcessExitReasons(ParcelReader& reader,
        ParcelWriter& writer, std::vector<uint64_t>& binder_offsets);
    static bool CheckPermissionForDevice(ParcelReader& reader,
        ParcelWriter& writer, std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<22, &BuiltinActivityManager::RegisterReceiverWithFeature>,
        raw_method<35, &BuiltinActivityManager::GetContentProvider>,
        raw_method<70, &BuiltinActivityManager::GetIntentSender>,
        raw_method<71, &BuiltinActivityManager::GetIntentSender>,
        raw_method<235, &BuiltinActivityManager::GetHistoricalProcessExitReasons>,
        raw_method<264, &BuiltinActivityManager::CheckPermissionForDevice>>{};
};

} // namespace winand::ipc::binder
