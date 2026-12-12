#include "winand/binder/services/user_manager.hpp"

namespace winand::ipc::binder {

bool BuiltinUserManager::IsUserUnlocked(int32_t user_id) {
    return user_id == 0;
}

bool BuiltinUserManager::IsHeadlessSystemUserMode() {
    return false;
}

std::u16string_view BuiltinUserManager::GetProfileType(int32_t user_id) {
    static_cast<void>(user_id);
    return {};
}

} // namespace winand::ipc::binder
