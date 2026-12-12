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

class BuiltinPackageManager final
    : public AidlService<BuiltinPackageManager,
                         "android.content.pm.IPackageManager"> {
public:
    static NullObj GetPackageInfo(std::u16string_view package_name,
                                  int64_t flags, int32_t user_id);
    static NullObj GetActivityInfo(ComponentName component,
                                   int64_t flags, int32_t user_id);
    static NullObj GetServiceInfo(ComponentName component,
                                  int64_t flags, int32_t user_id);
    static int32_t GetComponentEnabledSetting(ComponentName component,
                                              int32_t user_id);

    static constexpr auto methods = std::tuple<
        method<3, &BuiltinPackageManager::GetPackageInfo>,
        method<11, &BuiltinPackageManager::GetActivityInfo>,
        method<14, &BuiltinPackageManager::GetServiceInfo>,
        method<92, &BuiltinPackageManager::GetComponentEnabledSetting>>{};

    static bool QueryProperty(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);
    static bool SetComponentEnabledSettings(ParcelReader& reader, ParcelWriter& writer,
        std::vector<uint64_t>& binder_offsets);

    static constexpr auto raw_methods = std::tuple<
        raw_method<211, &BuiltinPackageManager::QueryProperty>,
        raw_method<90, &BuiltinPackageManager::SetComponentEnabledSettings>>{};
};

} // namespace winand::ipc::binder
