#include "winand/binder/services/package_manager.hpp"

namespace winand::ipc::binder {

NullObj BuiltinPackageManager::Handle(GetPackageInfo,
                                      std::u16string_view package_name,
                                      int64_t flags, int32_t user_id) {
    static_cast<void>(package_name);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

bool BuiltinPackageManager::HandleRaw(uint32_t code, ParcelReader& reader,
                                      ParcelWriter& writer) {
    static_cast<void>(reader);
    switch (code) {
    case 11: // getActivityInfo: ActivityInfo is not in the package catalog yet.
    case 14: // getServiceInfo: ServiceInfo is absent from the APK manifest.
        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(0); // Null Parcelable.
        return true;
    case 90: // setComponentEnabledSettings
        writer.WriteU32(0); // Runtime component state is not persisted yet.
        return true;
    case 92: // getComponentEnabledSetting
        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(0); // COMPONENT_ENABLED_STATE_DEFAULT.
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
