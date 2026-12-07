#include "winand/binder/services/window_manager.hpp"

namespace winand::ipc::binder {

bool BuiltinWindowManager::Handle(HasNavigationBar, int32_t display_id) {
    static_cast<void>(display_id);
    return false;
}

} // namespace winand::ipc::binder
