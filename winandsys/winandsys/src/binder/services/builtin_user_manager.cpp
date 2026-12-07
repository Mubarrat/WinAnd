#include "winand/binder/services/user_manager.hpp"

namespace winand::ipc::binder {

bool BuiltinUserManager::Handle(IsUserUnlocked, int32_t user_id) {
    return user_id == 0;
}

} // namespace winand::ipc::binder
