#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

struct IsUserUnlocked : AidlMethod<
    "android.os.IUserManager", 90, bool, int32_t> {};
struct IsHeadlessSystemUserMode : AidlMethod<
    "android.os.IUserManager", 34, bool> {};
struct GetProfileType : AidlMethod<
    "android.os.IUserManager", 74, std::u16string_view, int32_t> {};

class BuiltinUserManager final : public AidlService<
    BuiltinUserManager,
    "android.os.IUserManager",
    IsUserUnlocked,
    IsHeadlessSystemUserMode,
    GetProfileType> {
public:
    static bool Handle(IsUserUnlocked, int32_t user_id);
    static bool Handle(IsHeadlessSystemUserMode);
    static std::u16string_view Handle(GetProfileType, int32_t user_id);
};

} // namespace winand::ipc::binder
