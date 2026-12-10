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
    switch (code) {
    case 0xd3: { // queryProperty(String, int): no app properties are registered yet.
        const auto property_name = reader.ReadString16();
        const auto component_type = reader.ReadU32();
        if (!property_name || !component_type || property_name.value->empty()) return false;
        writer.WriteU32(0); // AIDL no-exception marker.
        writer.WriteU32(1); // Non-null ParceledListSlice.
        writer.WriteU32(0); // No matching properties are currently exposed.
        return true;
    }
    case 90: // setComponentEnabledSettings
        writer.WriteU32(0); // Runtime component state is not persisted yet.
        return true;
    default:
        return false;
    }
}

} // namespace winand::ipc::binder
