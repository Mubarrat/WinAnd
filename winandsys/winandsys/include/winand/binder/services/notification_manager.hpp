#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

class BuiltinNotificationManager final
    : public AidlService<BuiltinNotificationManager,
                         "android.app.INotificationManager"> {
public:
    static void DeleteNotificationChannel(std::u16string_view package_name,
                                          std::u16string_view channel_id);
    static void DeleteNotificationChannelGroup(std::u16string_view package_name,
                                              std::u16string_view group_id);

    static constexpr auto methods = std::tuple<
        method<49, &BuiltinNotificationManager::DeleteNotificationChannel>,
        method<55, &BuiltinNotificationManager::DeleteNotificationChannelGroup>>{};

    static bool SetNotificationChannelConfig(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<32, &BuiltinNotificationManager::SetNotificationChannelConfig>,
        raw_method<33, &BuiltinNotificationManager::SetNotificationChannelConfig>>{};
};

} // namespace winand::ipc::binder
