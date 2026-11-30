#pragma once

#include <Windows.h>

namespace winand::framework {

class CWnd {
public:
    HWND handle;
    explicit CWnd(HWND handle = nullptr) noexcept : handle(handle) {}
    explicit operator bool() const noexcept { return handle != nullptr; }
    void Show(int command) const noexcept;
    LRESULT SendMessage(UINT message, WPARAM word = 0, LPARAM data = 0) const noexcept;
};

} // namespace winand::framework
