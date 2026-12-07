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

NullObj BuiltinPackageManager::Handle(GetActivityInfo, ComponentName component,
                                      int64_t flags, int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

NullObj BuiltinPackageManager::Handle(GetServiceInfo, ComponentName component,
                                      int64_t flags, int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(flags);
    static_cast<void>(user_id);
    return {};
}

int32_t BuiltinPackageManager::Handle(GetComponentEnabledSetting,
                                      ComponentName component, int32_t user_id) {
    static_cast<void>(component);
    static_cast<void>(user_id);
    return 0; // COMPONENT_ENABLED_STATE_DEFAULT.
}

bool BuiltinPackageManager::HandleRaw(uint32_t code, ParcelReader& reader,
                                      ParcelWriter& writer) {
    static_cast<void>(reader);
    switch (code) {
    case 90: // setComponentEnabledSettings
        writer.WriteU32(0); // Runtime component state is not persisted yet.
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
