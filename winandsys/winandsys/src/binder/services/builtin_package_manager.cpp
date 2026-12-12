#include "winand/binder/services/package_manager.hpp"

namespace winand::ipc::binder {

NullObj BuiltinPackageManager::GetPackageInfo(std::u16string_view package_name,
                                              int64_t flags, int32_t user_id) {
    static_cast<void>(package_name);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

NullObj BuiltinPackageManager::GetActivityInfo(ComponentName component,
                                               int64_t flags, int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

NullObj BuiltinPackageManager::GetServiceInfo(ComponentName component,
                                              int64_t flags, int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

int32_t BuiltinPackageManager::GetComponentEnabledSetting(ComponentName component,
                                                          int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(user_id);
    return 0; // COMPONENT_ENABLED_STATE_DEFAULT.
}

// queryProperty(String, int): no app properties are registered yet.
bool BuiltinPackageManager::QueryProperty(ParcelReader& reader, ParcelWriter& writer,
                                          std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(binder_offsets);
    const auto property_name = reader.ReadString16();
    const auto component_type = reader.ReadU32();
    if (!property_name || !component_type || property_name.value->empty()) return false;
    writer.WriteU32(0); // AIDL no-exception marker.
    writer.WriteU32(1); // Non-null ParceledListSlice.
    writer.WriteU32(0); // No matching properties are currently exposed.
    return true;
}

bool BuiltinPackageManager::SetComponentEnabledSettings(
    ParcelReader& reader, ParcelWriter& writer,
    std::vector<uint64_t>& binder_offsets) {
    static_cast<void>(reader);
    static_cast<void>(binder_offsets);
    writer.WriteU32(0); // Runtime component state is not persisted yet.
    return true;
}

} // namespace winand::ipc::binder
