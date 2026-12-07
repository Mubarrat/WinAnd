#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

struct ComponentName {
    std::u16string_view package_name;
    std::u16string_view class_name;

    static ParcelResult<ComponentName> ReadParcel(ParcelReader& reader) {
        const auto present = reader.ReadU32();
        if (!present) return {std::nullopt, present.error};
        if (*present.value != 1)
            return {std::nullopt, ParcelError::invalid_value};
        const auto package_name = reader.ReadString16();
        const auto class_name = reader.ReadString16();
        if (!package_name) return {std::nullopt, package_name.error};
        if (!class_name) return {std::nullopt, class_name.error};
        return {ComponentName{*package_name.value, *class_name.value}, ParcelError::none};
    }
};

struct GetPackageInfo : AidlMethod<
    "android.content.pm.IPackageManager", 3, NullObj,
    std::u16string_view, int64_t, int32_t> {};
struct GetActivityInfo : AidlMethod<
    "android.content.pm.IPackageManager", 11, NullObj,
    ComponentName, int64_t, int32_t> {};
struct GetServiceInfo : AidlMethod<
    "android.content.pm.IPackageManager", 14, NullObj,
    ComponentName, int64_t, int32_t> {};
struct GetComponentEnabledSetting : AidlMethod<
    "android.content.pm.IPackageManager", 92, int32_t,
    ComponentName, int32_t> {};

class BuiltinPackageManager final : public AidlService<
    BuiltinPackageManager,
    "android.content.pm.IPackageManager",
    GetPackageInfo,
    GetActivityInfo,
    GetServiceInfo,
    GetComponentEnabledSetting> {
public:
    static NullObj Handle(GetPackageInfo, std::u16string_view package_name,
                          int64_t flags, int32_t user_id);
    static NullObj Handle(GetActivityInfo, ComponentName component, int64_t flags,
                          int32_t user_id);
    static NullObj Handle(GetServiceInfo, ComponentName component, int64_t flags,
                          int32_t user_id);
    static int32_t Handle(GetComponentEnabledSetting, ComponentName component,
                          int32_t user_id);
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
