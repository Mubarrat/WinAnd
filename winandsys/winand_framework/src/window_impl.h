#pragma once

#include "msg_traits.h"
#include <concepts>
#include <string_view>
#include <type_traits>
#include <utility>

namespace winand::framework {

// ============================================================================
// 1. COMPILE-TIME WINDOW TRAITS (Styles, ExStyles, Class Appearance, DWM)
// ============================================================================

template<class Window>
struct WndStyleTraits {
    static constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
};

template<class Window>
struct WndExStyleTraits {
    static constexpr DWORD ex_style = 0;
};

template<class Window>
struct WndClassTraits {
    static constexpr UINT class_style = CS_HREDRAW | CS_VREDRAW;
    static inline HBRUSH background = nullptr;
    static inline LPCWSTR cursor = IDC_ARROW; // Works with IDC_ARROW & custom strings!
    static inline LPCWSTR icon = nullptr;
    static inline LPCWSTR icon_sm = nullptr;
};

// Optional concept: catches invalid Self usage at compile time
template<class Self, class Base>
concept DerivedWindowImpl = std::is_base_of_v<Base, std::remove_cvref_t<Self>> &&
                            !std::is_same_v<Base, std::remove_cvref_t<Self>>;

// ============================================================================
// 2. HARDENED DEDUCING-THIS `CWndImpl`
// ============================================================================

template<class TWnd, class Messages = DefaultMessages>
class CWndImpl;

template<class TWnd, UINT... Messages>
class CWndImpl<TWnd, MessageList<Messages...>> : public TWnd {
protected:
    CWndImpl() noexcept = default;

    CWndImpl(const CWndImpl&) = delete;
    CWndImpl& operator=(const CWndImpl&) = delete;

    // Safe move support: rebinds GWLP_USERDATA to the new `this` address!
    CWndImpl(CWndImpl&& other) noexcept : TWnd(std::exchange(other.handle, nullptr)) {
        if (this->handle) {
            ::SetWindowLongPtrW(this->handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        }
    }

    CWndImpl& operator=(CWndImpl&& other) noexcept {
        if (this != &other) {
            Destroy();
            this->handle = std::exchange(other.handle, nullptr);
            if (this->handle) {
                ::SetWindowLongPtrW(this->handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            }
        }
        return *this;
    }

    ~CWndImpl() {
        Destroy();
    }

public:
    TWnd Window() const noexcept { return TWnd(this->handle); }
    explicit operator bool() const noexcept { return this->handle != nullptr && ::IsWindow(this->handle); }

    bool Destroy() noexcept {
        if (!this->handle) return false;
        HWND hwnd = std::exchange(this->handle, nullptr);
        // Derived class destructor has already run if called from ~CWndImpl,
        // so clear GWLP_USERDATA first to prevent dispatching to a half-destroyed object.
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return ::DestroyWindow(hwnd) != FALSE;
    }

    HWND Detach() noexcept {
        if (this->handle) {
            ::SetWindowLongPtrW(this->handle, GWLP_USERDATA, 0);
        }
        return std::exchange(this->handle, nullptr);
    }

    // Overload 1: Full control over position, parent, and menu/ID
    template<class Self>
        requires DerivedWindowImpl<Self, CWndImpl>
    bool Create(this Self& self, HINSTANCE instance, const wchar_t* title,
                int x, int y, int width, int height,
                HWND parent = nullptr, HMENU menu = nullptr) noexcept {
        if (self.handle) return false;
        if (!instance) instance = ::GetModuleHandleW(nullptr);

        const wchar_t* className = ResolveClassName<Self>();
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(WNDCLASSEXW);

        if (::GetClassInfoExW(instance, className, &wc)) {
            if (wc.lpfnWndProc != &WindowProcedure<Self>) return false;
        } else {
            wc.style         = WndClassTraits<Self>::class_style;
            wc.lpfnWndProc   = &WindowProcedure<Self>;
            wc.hInstance     = instance;
            wc.hIcon         = WndClassTraits<Self>::icon ? ::LoadIconW(instance, WndClassTraits<Self>::icon) : nullptr;
            wc.hIconSm       = WndClassTraits<Self>::icon_sm ? ::LoadIconW(instance, WndClassTraits<Self>::icon_sm) : nullptr;
            wc.hCursor       = WndClassTraits<Self>::cursor ? ::LoadCursorW(nullptr, WndClassTraits<Self>::cursor) : nullptr;
            wc.hbrBackground = WndClassTraits<Self>::background;
            wc.lpszClassName = className;
            if (!::RegisterClassExW(&wc)) return false;
        }

        const HWND created = ::CreateWindowExW(
            WndExStyleTraits<Self>::ex_style,
            className,
            title,
            WndStyleTraits<Self>::style,
            x, y, width, height,
            parent, menu, instance, &self
        );

        return created != nullptr;
    }

    // Overload 2: Convenient CW_USEDEFAULT overload (matches your original signature)
    template<class Self>
        requires DerivedWindowImpl<Self, CWndImpl>
    bool Create(this Self& self, HINSTANCE instance, const wchar_t* title,
                int width, int height, HWND parent = nullptr, HMENU menu = nullptr) noexcept {
        return self.Create(instance, title, CW_USEDEFAULT, CW_USEDEFAULT, width, height, parent, menu);
    }

private:
    // Uses Self::GetWndClassName() if defined, otherwise generates a unique class name per type!
    template<class Self>
    static const wchar_t* ResolveClassName() noexcept {
        if constexpr (requires { { Self::GetWndClassName() } -> std::convertible_to<const wchar_t*>; }) {
            return Self::GetWndClassName();
        } else {
            static const wchar_t* autoName = []() noexcept {
                // Convert __FUNCSIG__ into a unique wide string once per Self type
                constexpr std::string_view sig = __FUNCSIG__;
                static wchar_t buf[256]{};
                std::size_t out = 0;
                for (char c : sig) {
                    if (out + 1 >= std::size(buf)) break;
                    buf[out++] = static_cast<wchar_t>(static_cast<unsigned char>(c));
                }
                buf[out] = L'\0';
                return buf;
            }();
            return autoName;
        }
    }

    template<class Self>
    static LRESULT CALLBACK WindowProcedure(HWND handle, UINT message, WPARAM word, LPARAM data) noexcept {
        auto* self = reinterpret_cast<Self*>(::GetWindowLongPtrW(handle, GWLP_USERDATA));

        if (message == WM_NCCREATE) {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(data);
            self = static_cast<Self*>(creation ? creation->lpCreateParams : nullptr);
            if (!self) return FALSE;

            ::SetLastError(ERROR_SUCCESS);
            if (!::SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self)) &&
                ::GetLastError() != ERROR_SUCCESS) {
                return FALSE;
            }
            self->handle = handle;
        }

        if (self) {
            // Dispatch BEFORE clearing handle/USERDATA on WM_NCDESTROY so OnNcDestroy still sees a valid HWND!
            const auto result = DispatchMessages<Messages...>(*self, TWnd(handle), message, word, data);

            if (message == WM_NCDESTROY) {
                ::SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
                self->handle = nullptr;
            }

            if (result) return *result;
        }

        return ::DefWindowProcW(handle, message, word, data);
    }
};

} // namespace winand::framework
