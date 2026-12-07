#pragma once

#include "winand/binder/aidl_service.hpp"

#include <cstdint>

namespace winand::ipc::binder {

struct HasNavigationBar : AidlMethod<
    "android.view.IWindowManager", 78, bool, int32_t> {};

class BuiltinWindowManager final : public AidlService<
    BuiltinWindowManager,
    "android.view.IWindowManager",
    HasNavigationBar> {
public:
    static bool Handle(HasNavigationBar, int32_t display_id);
};

} // namespace winand::ipc::binder
