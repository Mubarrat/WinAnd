#include "winand/binder/services/notification_manager.hpp"

namespace winand::ipc::binder {

void BuiltinNotificationManager::DeleteNotificationChannel(
    std::u16string_view package_name, std::u16string_view channel_id) {
    static_cast<void>(package_name);
    static_cast<void>(channel_id);
}

void BuiltinNotificationManager::DeleteNotificationChannelGroup(
    std::u16string_view package_name, std::u16string_view group_id) {
    static_cast<void>(package_name);
    static_cast<void>(group_id);
}

bool BuiltinNotificationManager::SetNotificationChannelConfig(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // AIDL no-exception marker; channel config is not persisted yet.
    return true;
}

} // namespace winand::ipc::binder
