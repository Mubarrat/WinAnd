#include "winand/binder/services/notification_manager.hpp"

namespace winand::ipc::binder {

void BuiltinNotificationManager::Handle(DeleteNotificationChannel,
                                        std::u16string_view package_name,
                                        std::u16string_view channel_id) {
    static_cast<void>(package_name);
    static_cast<void>(channel_id);
}

void BuiltinNotificationManager::Handle(DeleteNotificationChannelGroup,
                                         std::u16string_view package_name,
                                         std::u16string_view group_id) {
    static_cast<void>(package_name);
    static_cast<void>(group_id);
}

bool BuiltinNotificationManager::HandleRaw(uint32_t code, ParcelReader& reader,
                                           ParcelWriter& writer) {
    static_cast<void>(reader);
    if (code != 32 && code != 33) return false;
    writer.WriteU32(0); // AIDL no-exception marker; channel config is not persisted yet.
    return true;
}

} // namespace winand::ipc::binder
