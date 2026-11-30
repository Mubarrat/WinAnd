#pragma once

#include <Windows.h>

namespace winand::framework {

class CWnd {
public:
    CWnd(const CWnd&) = delete;
    CWnd& operator=(const CWnd&) = delete;
    HWND Handle() const noexcept { return window_; }

protected:
    CWnd() = default;
    virtual ~CWnd();
    HRESULT Create(const wchar_t* class_name, const wchar_t* title, HICON icon,
                   DWORD style, HWND owner = nullptr);
    void Destroy() noexcept;
    virtual LRESULT OnMessage(HWND window, UINT message, WPARAM word, LPARAM data);

private:
    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM word, LPARAM data);
    HWND window_ = nullptr;
    HINSTANCE instance_ = nullptr;
    const wchar_t* registered_class_ = nullptr;
};

} // namespace winand::framework
