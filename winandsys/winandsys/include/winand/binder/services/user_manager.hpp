#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

struct IsUserUnlocked : AidlMethod<
    "android.os.IUserManager", 90, bool, int32_t> {};

class BuiltinUserManager final : public AidlService<
    BuiltinUserManager,
    "android.os.IUserManager",
    IsUserUnlocked> {
public:
    static bool Handle(IsUserUnlocked, int32_t user_id);
};

} // namespace winand::ipc::binder
