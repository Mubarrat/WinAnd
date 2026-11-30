#include "window.h"

namespace winand::framework {

CWnd::~CWnd() {
    Destroy();
    if (registered_class_) UnregisterClassW(registered_class_, instance_);
}

HRESULT CWnd::Create(const wchar_t* class_name, const wchar_t* title, HICON icon,
                     DWORD style, HWND owner) {
    if (window_ || registered_class_) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    instance_ = GetModuleHandleW(nullptr);
    WNDCLASSW window{};
    window.lpfnWndProc = Procedure;
    window.hInstance = instance_;
    window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window.hIcon = icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
    window.lpszClassName = class_name;
    if (RegisterClassW(&window)) {
        registered_class_ = class_name;
    } else {
        const auto error = GetLastError();
        if (error != ERROR_CLASS_ALREADY_EXISTS) return HRESULT_FROM_WIN32(error);
        WNDCLASSW existing{};
        if (!GetClassInfoW(instance_, class_name, &existing) || existing.lpfnWndProc != Procedure)
            return HRESULT_FROM_WIN32(ERROR_CLASS_ALREADY_EXISTS);
    }
    const auto created = CreateWindowExW(0, class_name, title, style,
        CW_USEDEFAULT, CW_USEDEFAULT, 1024, 768, owner, nullptr, instance_, this);
    return created ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

void CWnd::Destroy() noexcept {
    if (window_) DestroyWindow(window_);
}

LRESULT CWnd::OnMessage(HWND window, UINT message, WPARAM word, LPARAM data) {
    if (message == WM_CLOSE) {
        Destroy();
        return 0;
    }
    return DefWindowProcW(window, message, word, data);
}

LRESULT CALLBACK CWnd::Procedure(HWND window, UINT message, WPARAM word, LPARAM data) {
    auto* self = reinterpret_cast<CWnd*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(data);
        self = static_cast<CWnd*>(creation->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, word, data);
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        self->window_ = nullptr;
    }
    return self->OnMessage(window, message, word, data);
}

} // namespace winand::framework
