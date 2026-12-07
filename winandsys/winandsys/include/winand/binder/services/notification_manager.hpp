#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

struct DeleteNotificationChannel : AidlMethod<
    "android.app.INotificationManager", 49, void,
    std::u16string_view, std::u16string_view> {};
struct DeleteNotificationChannelGroup : AidlMethod<
    "android.app.INotificationManager", 55, void,
    std::u16string_view, std::u16string_view> {};

class BuiltinNotificationManager final : public AidlService<
    BuiltinNotificationManager,
    "android.app.INotificationManager",
    DeleteNotificationChannel,
    DeleteNotificationChannelGroup> {
public:
    static void Handle(DeleteNotificationChannel, std::u16string_view package_name,
                       std::u16string_view channel_id);
    static void Handle(DeleteNotificationChannelGroup, std::u16string_view package_name,
                       std::u16string_view group_id);
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
