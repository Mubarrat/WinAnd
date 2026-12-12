#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

class BuiltinUserManager final
    : public AidlService<BuiltinUserManager, "android.os.IUserManager"> {
public:
    static bool IsUserUnlocked(int32_t user_id);
    static bool IsHeadlessSystemUserMode();
    static std::u16string_view GetProfileType(int32_t user_id);

    static constexpr auto methods = std::tuple<
        method<90, &BuiltinUserManager::IsUserUnlocked>,
        method<34, &BuiltinUserManager::IsHeadlessSystemUserMode>,
        method<74, &BuiltinUserManager::GetProfileType>>{};
};

} // namespace winand::ipc::binder
