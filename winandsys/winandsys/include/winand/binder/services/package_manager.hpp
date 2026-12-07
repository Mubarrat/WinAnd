#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>
#include <string_view>

namespace winand::ipc::binder {

struct GetPackageInfo : AidlMethod<
    "android.content.pm.IPackageManager", 3, NullObj,
    std::u16string_view, int64_t, int32_t> {};

class BuiltinPackageManager final : public AidlService<
    BuiltinPackageManager,
    "android.content.pm.IPackageManager",
    GetPackageInfo> {
public:
    static NullObj Handle(GetPackageInfo, std::u16string_view package_name,
                          int64_t flags, int32_t user_id);
    static bool HandleRaw(uint32_t code, ParcelReader& reader, ParcelWriter& writer);
};

} // namespace winand::ipc::binder
