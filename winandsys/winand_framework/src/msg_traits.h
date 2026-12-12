#pragma once

#include "window.h"

#include <windowsx.h>
#include <concepts>
#include <optional>
#include <type_traits>
#include <utility>

namespace winand::framework {

inline constexpr UINT WM_WINAND_RUNTIME_EVENT = WM_APP + 0x51;

template<class Fn, class... Args>
constexpr std::optional<LRESULT> InvokeMsgHandler(Fn&& fn, Args&&... args) noexcept {
    using Ret = std::invoke_result_t<Fn, Args...>;
    if constexpr (std::is_void_v<Ret>) {
        std::forward<Fn>(fn)(std::forward<Args>(args)...);
        return LRESULT{0};
    } else if constexpr (std::is_same_v<Ret, bool>) {
        return std::forward<Fn>(fn)(std::forward<Args>(args)...)
            ? std::optional<LRESULT>{TRUE}
            : std::nullopt;
    } else if constexpr (std::is_same_v<Ret, std::optional<LRESULT>>) {
        return std::forward<Fn>(fn)(std::forward<Args>(args)...);
    } else {
        return static_cast<LRESULT>(std::forward<Fn>(fn)(std::forward<Args>(args)...));
    }
}

template<UINT Message>
struct MsgTraits {
    template<class Impl> static constexpr bool CanHandle = false;
};

template<UINT Message>
struct PointerMessage {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT id) {
        impl.OnPointer(window, Message, id);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return impl.OnPointer(window, Message, GET_POINTERID_WPARAM(word));
    }
};

template<> struct MsgTraits<WM_POINTERDOWN> : PointerMessage<WM_POINTERDOWN> {};
template<> struct MsgTraits<WM_POINTERUPDATE> : PointerMessage<WM_POINTERUPDATE> {};
template<> struct MsgTraits<WM_POINTERUP> : PointerMessage<WM_POINTERUP> {};
template<> struct MsgTraits<WM_POINTERCAPTURECHANGED> : PointerMessage<WM_POINTERCAPTURECHANGED> {};

// --- Lifecycle & Creation ---

template<>
struct MsgTraits<WM_NCCREATE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, const CREATESTRUCTW& cs) {
        impl.OnNcCreate(window, cs);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](const CREATESTRUCTW& cs) { return impl.OnNcCreate(window, cs); },
                                *reinterpret_cast<const CREATESTRUCTW*>(data));
    }
};

template<>
struct MsgTraits<WM_CREATE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, const CREATESTRUCTW& cs) {
        impl.OnCreate(window, cs);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](const CREATESTRUCTW& cs) { return impl.OnCreate(window, cs); },
                                *reinterpret_cast<const CREATESTRUCTW*>(data));
    }
};

template<>
struct MsgTraits<WM_CLOSE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) { impl.OnClose(window); };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnClose(window); });
    }
};

template<>
struct MsgTraits<WM_DESTROY> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) { impl.OnDestroy(window); };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnDestroy(window); });
    }
};

template<>
struct MsgTraits<WM_NCDESTROY> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) { impl.OnNcDestroy(window); };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnNcDestroy(window); });
    }
};

// --- Painting & Rendering ---

template<>
struct MsgTraits<WM_PAINT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HDC dc, const RECT& rect) {
        impl.OnPaint(window, dc, rect);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        PAINTSTRUCT paint{};
        if (const auto dc = ::BeginPaint(window.handle, &paint)) {
            impl.OnPaint(window, dc, paint.rcPaint);
            ::EndPaint(window.handle, &paint);
        }
        return LRESULT{0};
    }
};

template<>
struct MsgTraits<WM_NCPAINT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HRGN rgn) {
        impl.OnNcPaint(window, rgn);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](HRGN rgn) { return impl.OnNcPaint(window, rgn); },
                                reinterpret_cast<HRGN>(word));
    }
};

template<>
struct MsgTraits<WM_ERASEBKGND> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HDC dc) {
        impl.OnEraseBackground(window, dc);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](HDC dc) { return impl.OnEraseBackground(window, dc); },
                                reinterpret_cast<HDC>(word));
    }
};

template<>
struct MsgTraits<WM_PRINTCLIENT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HDC dc, UINT flags) {
        { impl.OnPrintClient(window, dc, flags) } -> std::convertible_to<bool>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        if (impl.OnPrintClient(window, reinterpret_cast<HDC>(word), static_cast<UINT>(data))) return 0;
        return std::nullopt;
    }
};

template<>
struct MsgTraits<WM_SETREDRAW> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, bool redraw) {
        impl.OnSetRedraw(window, redraw);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](bool redraw) { return impl.OnSetRedraw(window, redraw); }, word != FALSE);
    }
};

// --- Geometry, Sizing, Moving & DPI ---

template<>
struct MsgTraits<WM_SIZE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT type, int cx, int cy) {
        impl.OnSize(window, type, cx, cy);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT type, int cx, int cy) { return impl.OnSize(window, type, cx, cy); },
            static_cast<UINT>(word), static_cast<int>(LOWORD(data)), static_cast<int>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_EXITSIZEMOVE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) {
        impl.OnExitSizeMove(window);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnExitSizeMove(window); });
    }
};

template<>
struct MsgTraits<WM_SIZING> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT edge, RECT& rect) {
        impl.OnSizing(window, edge, rect);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT edge, RECT& rect) { return impl.OnSizing(window, edge, rect); },
            static_cast<UINT>(word), *reinterpret_cast<RECT*>(data)
        );
    }
};

template<>
struct MsgTraits<WM_MOVE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, int x, int y) {
        impl.OnMove(window, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](int x, int y) { return impl.OnMove(window, x, y); },
            GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_MOVING> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, RECT& rect) {
        impl.OnMoving(window, rect);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](RECT& rect) { return impl.OnMoving(window, rect); },
                                *reinterpret_cast<RECT*>(data));
    }
};

template<>
struct MsgTraits<WM_GETMINMAXINFO> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, MINMAXINFO& mmi) {
        impl.OnGetMinMaxInfo(window, mmi);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](MINMAXINFO& mmi) { return impl.OnGetMinMaxInfo(window, mmi); },
                                *reinterpret_cast<MINMAXINFO*>(data));
    }
};

template<>
struct MsgTraits<WM_WINDOWPOSCHANGING> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, WINDOWPOS& pos) {
        impl.OnWindowPosChanging(window, pos);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](WINDOWPOS& pos) { return impl.OnWindowPosChanging(window, pos); },
                                *reinterpret_cast<WINDOWPOS*>(data));
    }
};

template<>
struct MsgTraits<WM_WINDOWPOSCHANGED> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, const WINDOWPOS& pos) {
        impl.OnWindowPosChanged(window, pos);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](const WINDOWPOS& pos) { return impl.OnWindowPosChanged(window, pos); },
                                *reinterpret_cast<const WINDOWPOS*>(data));
    }
};

template<>
struct MsgTraits<WM_NCCALCSIZE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, bool calcValidRects, LPARAM data) {
        impl.OnNcCalcSize(window, calcValidRects, data);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](bool calc, LPARAM lp) { return impl.OnNcCalcSize(window, calc, lp); },
                                word != FALSE, data);
    }
};

template<>
struct MsgTraits<WM_NCHITTEST> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, POINT pt) {
        impl.OnNcHitTest(window, pt);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](POINT pt) { return impl.OnNcHitTest(window, pt); },
                                POINT{ GET_X_LPARAM(data), GET_Y_LPARAM(data) });
    }
};

template<>
struct MsgTraits<WM_DPICHANGED> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT xDpi, UINT yDpi, const RECT& rect) {
        impl.OnDpiChanged(window, xDpi, yDpi, rect);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT xDpi, UINT yDpi, const RECT& rect) { return impl.OnDpiChanged(window, xDpi, yDpi, rect); },
            LOWORD(word), HIWORD(word), *reinterpret_cast<const RECT*>(data)
        );
    }
};

template<>
struct MsgTraits<WM_SHOWWINDOW> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, bool shown, UINT status) {
        impl.OnShowWindow(window, shown, status);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](bool shown, UINT status) { return impl.OnShowWindow(window, shown, status); },
                                word != FALSE, static_cast<UINT>(data));
    }
};

// --- Mouse & Cursor Input ---

template<>
struct MsgTraits<WM_MOUSEMOVE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnMouseMove(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnMouseMove(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_MOUSELEAVE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) { impl.OnMouseLeave(window); };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnMouseLeave(window); });
    }
};

template<>
struct MsgTraits<WM_MOUSEHOVER> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnMouseHover(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnMouseHover(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_LBUTTONDOWN> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnLButtonDown(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnLButtonDown(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_LBUTTONUP> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnLButtonUp(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnLButtonUp(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_LBUTTONDBLCLK> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnLButtonDblClk(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnLButtonDblClk(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_RBUTTONDOWN> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnRButtonDown(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnRButtonDown(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_RBUTTONUP> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnRButtonUp(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnRButtonUp(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_RBUTTONDBLCLK> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnRButtonDblClk(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnRButtonDblClk(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_MBUTTONDOWN> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnMButtonDown(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnMButtonDown(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_MBUTTONUP> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, int x, int y) {
        impl.OnMButtonUp(window, flags, x, y);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, int x, int y) { return impl.OnMButtonUp(window, flags, x, y); },
            static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data)
        );
    }
};

template<>
struct MsgTraits<WM_MOUSEWHEEL> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, short delta, POINT pt) {
        impl.OnMouseWheel(window, flags, delta, pt);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, short delta, POINT pt) { return impl.OnMouseWheel(window, flags, delta, pt); },
            GET_KEYSTATE_WPARAM(word), GET_WHEEL_DELTA_WPARAM(word), POINT{ GET_X_LPARAM(data), GET_Y_LPARAM(data) }
        );
    }
};

template<>
struct MsgTraits<WM_MOUSEHWHEEL> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT flags, short delta, POINT pt) {
        impl.OnMouseHWheel(window, flags, delta, pt);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT flags, short delta, POINT pt) { return impl.OnMouseHWheel(window, flags, delta, pt); },
            GET_KEYSTATE_WPARAM(word), GET_WHEEL_DELTA_WPARAM(word), POINT{ GET_X_LPARAM(data), GET_Y_LPARAM(data) }
        );
    }
};

template<>
struct MsgTraits<WM_SETCURSOR> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HWND target, UINT hitTest, UINT mouseMsg) {
        impl.OnSetCursor(window, target, hitTest, mouseMsg);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](HWND target, UINT hit, UINT msg) { return impl.OnSetCursor(window, target, hit, msg); },
            reinterpret_cast<HWND>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_CAPTURECHANGED> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HWND newCapture) {
        impl.OnCaptureChanged(window, newCapture);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](HWND target) { return impl.OnCaptureChanged(window, target); },
                                reinterpret_cast<HWND>(data));
    }
};

// --- Keyboard, Focus & Activation ---

template<>
struct MsgTraits<WM_KEYDOWN> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT vk, UINT repeat, UINT flags) {
        impl.OnKeyDown(window, vk, repeat, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT vk, UINT rep, UINT flg) { return impl.OnKeyDown(window, vk, rep, flg); },
            static_cast<UINT>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_KEYUP> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT vk, UINT repeat, UINT flags) {
        impl.OnKeyUp(window, vk, repeat, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT vk, UINT rep, UINT flg) { return impl.OnKeyUp(window, vk, rep, flg); },
            static_cast<UINT>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_SYSKEYDOWN> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT vk, UINT repeat, UINT flags) {
        impl.OnSysKeyDown(window, vk, repeat, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT vk, UINT rep, UINT flg) { return impl.OnSysKeyDown(window, vk, rep, flg); },
            static_cast<UINT>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_SYSKEYUP> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT vk, UINT repeat, UINT flags) {
        impl.OnSysKeyUp(window, vk, repeat, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT vk, UINT rep, UINT flg) { return impl.OnSysKeyUp(window, vk, rep, flg); },
            static_cast<UINT>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_CHAR> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, wchar_t ch, UINT repeat, UINT flags) {
        impl.OnChar(window, ch, repeat, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](wchar_t ch, UINT rep, UINT flg) { return impl.OnChar(window, ch, rep, flg); },
            static_cast<wchar_t>(word), static_cast<UINT>(LOWORD(data)), static_cast<UINT>(HIWORD(data))
        );
    }
};

template<>
struct MsgTraits<WM_IME_COMPOSITION> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, WPARAM value, LPARAM flags) {
        impl.OnImeComposition(window, value, flags);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM value, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](WPARAM composition, LPARAM flags) {
                return impl.OnImeComposition(window, composition, flags);
            }, value, data);
    }
};

template<>
struct MsgTraits<WM_SETFOCUS> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HWND prevFocus) {
        impl.OnSetFocus(window, prevFocus);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](HWND prev) { return impl.OnSetFocus(window, prev); },
                                reinterpret_cast<HWND>(word));
    }
};

template<>
struct MsgTraits<WM_KILLFOCUS> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HWND nextFocus) {
        impl.OnKillFocus(window, nextFocus);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](HWND next) { return impl.OnKillFocus(window, next); },
                                reinterpret_cast<HWND>(word));
    }
};

template<>
struct MsgTraits<WM_ACTIVATE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT state, bool minimized, HWND other) {
        impl.OnActivate(window, state, minimized, other);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT st, bool min, HWND oth) { return impl.OnActivate(window, st, min, oth); },
            static_cast<UINT>(LOWORD(word)), HIWORD(word) != FALSE, reinterpret_cast<HWND>(data)
        );
    }
};

template<>
struct MsgTraits<WM_ENABLE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, bool enabled) {
        impl.OnEnable(window, enabled);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](bool en) { return impl.OnEnable(window, en); }, word != FALSE);
    }
};

template<>
struct MsgTraits<WM_GETDLGCODE> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT vk, MSG* msg) {
        impl.OnGetDlgCode(window, vk, msg);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](UINT vk, MSG* m) { return impl.OnGetDlgCode(window, vk, m); },
                                static_cast<UINT>(word), reinterpret_cast<MSG*>(data));
    }
};

// --- Controls, Notifications, Scrolling, Timers & Theme/DWM ---

template<>
struct MsgTraits<WM_COMMAND> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, WORD id, WORD code, HWND ctl) {
        { impl.OnCommand(id, code, ctl) } -> std::convertible_to<bool>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd, WPARAM word, LPARAM data) noexcept {
        if (impl.OnCommand(LOWORD(word), HIWORD(word), reinterpret_cast<HWND>(data))) return 0;
        return std::nullopt;
    }
};

template<>
struct MsgTraits<WM_SYSCOMMAND> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT cmd, int x, int y) {
        { impl.OnSysCommand(window, cmd, x, y) } -> std::convertible_to<bool>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        if (impl.OnSysCommand(window, static_cast<UINT>(word), GET_X_LPARAM(data), GET_Y_LPARAM(data))) return 0;
        return std::nullopt;
    }
};

template<>
struct MsgTraits<WM_NOTIFY> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT id, NMHDR* hdr) {
        impl.OnNotify(window, id, hdr);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](UINT id, NMHDR* hdr) { return impl.OnNotify(window, id, hdr); },
                                static_cast<UINT>(word), reinterpret_cast<NMHDR*>(data));
    }
};

template<>
struct MsgTraits<WM_DRAWITEM> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, DRAWITEMSTRUCT* item) {
        { impl.OnDrawItem(item) } -> std::convertible_to<bool>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd, WPARAM, LPARAM data) noexcept {
        if (impl.OnDrawItem(reinterpret_cast<DRAWITEMSTRUCT*>(data))) return TRUE;
        return std::nullopt;
    }
};

template<>
struct MsgTraits<WM_MEASUREITEM> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, UINT id, MEASUREITEMSTRUCT* item) {
        { impl.OnMeasureItem(id, item) } -> std::convertible_to<bool>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd, WPARAM word, LPARAM data) noexcept {
        if (impl.OnMeasureItem(static_cast<UINT>(word), reinterpret_cast<MEASUREITEMSTRUCT*>(data))) return TRUE;
        return std::nullopt;
    }
};

template<>
struct MsgTraits<WM_CTLCOLORSTATIC> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, HDC dc, HWND ctl) {
        { impl.OnCtlColorStatic(dc, ctl) } -> std::convertible_to<HBRUSH>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd, WPARAM word, LPARAM data) noexcept {
        if (HBRUSH brush = impl.OnCtlColorStatic(reinterpret_cast<HDC>(word), reinterpret_cast<HWND>(data)))
            return reinterpret_cast<LRESULT>(brush);
        return std::nullopt;
    }
};

template<> struct MsgTraits<WM_CTLCOLOREDIT> : MsgTraits<WM_CTLCOLORSTATIC> {};
template<> struct MsgTraits<WM_CTLCOLORBTN>  : MsgTraits<WM_CTLCOLORSTATIC> {};

template<>
struct MsgTraits<WM_HSCROLL> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT code, UINT pos, HWND scrollBar) {
        impl.OnHScroll(window, code, pos, scrollBar);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT code, UINT pos, HWND sb) { return impl.OnHScroll(window, code, pos, sb); },
            static_cast<UINT>(LOWORD(word)), static_cast<UINT>(HIWORD(word)), reinterpret_cast<HWND>(data)
        );
    }
};

template<>
struct MsgTraits<WM_VSCROLL> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT code, UINT pos, HWND scrollBar) {
        impl.OnVScroll(window, code, pos, scrollBar);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler(
            [&](UINT code, UINT pos, HWND sb) { return impl.OnVScroll(window, code, pos, sb); },
            static_cast<UINT>(LOWORD(word)), static_cast<UINT>(HIWORD(word)), reinterpret_cast<HWND>(data)
        );
    }
};

template<>
struct MsgTraits<WM_TIMER> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT_PTR timerId) {
        impl.OnTimer(window, timerId);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](UINT_PTR id) { return impl.OnTimer(window, id); },
                                static_cast<UINT_PTR>(word));
    }
};

template<>
struct MsgTraits<WM_WINAND_RUNTIME_EVENT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, UINT event) {
        impl.OnRuntimeEvent(window, event);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
        return InvokeMsgHandler([&](UINT event) { return impl.OnRuntimeEvent(window, event); },
                                static_cast<UINT>(word));
    }
};

template<>
struct MsgTraits<WM_SETFONT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HFONT font, bool redraw) {
        impl.OnSetFont(window, font, redraw);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](HFONT font, bool redraw) { return impl.OnSetFont(window, font, redraw); },
                                reinterpret_cast<HFONT>(word), LOWORD(data) != FALSE);
    }
};

template<>
struct MsgTraits<WM_GETFONT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) {
        { impl.OnGetFont(window) } -> std::convertible_to<HFONT>;
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return reinterpret_cast<LRESULT>(impl.OnGetFont(window));
    }
};

template<>
struct MsgTraits<WM_SETTEXT> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, const wchar_t* text) {
        impl.OnSetText(window, text);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM data) noexcept {
        return InvokeMsgHandler([&](const wchar_t* text) { return impl.OnSetText(window, text); },
                                reinterpret_cast<const wchar_t*>(data));
    }
};

template<>
struct MsgTraits<WM_CONTEXTMENU> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HWND target, POINT pt) {
        impl.OnContextMenu(window, target, pt);
    };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM data) noexcept {
        return InvokeMsgHandler([&](HWND target, POINT pt) { return impl.OnContextMenu(window, target, pt); },
                                reinterpret_cast<HWND>(word), POINT{ GET_X_LPARAM(data), GET_Y_LPARAM(data) });
    }
};

// template<>
// struct MsgTraits<WM_DROPFILES> {
//     template<class Impl>
//     static constexpr bool CanHandle = requires(Impl& impl, CWnd window, HDROP drop) {
//         impl.OnDropFiles(window, drop);
//     };

//     static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM word, LPARAM) noexcept {
//         return InvokeMsgHandler([&](HDROP drop) { return impl.OnDropFiles(window, drop); },
//                                 reinterpret_cast<HDROP>(word));
//     }
// };

template<>
struct MsgTraits<WM_THEMECHANGED> {
    template<class Impl>
    static constexpr bool CanHandle = requires(Impl& impl, CWnd window) { impl.OnThemeChanged(window); };

    static std::optional<LRESULT> Dispatch(auto& impl, CWnd window, WPARAM, LPARAM) noexcept {
        return InvokeMsgHandler([&] { return impl.OnThemeChanged(window); });
    }
};

template<> struct MsgTraits<WM_SETTINGCHANGE>         : MsgTraits<WM_THEMECHANGED> {};
template<> struct MsgTraits<WM_SYSCOLORCHANGE>        : MsgTraits<WM_THEMECHANGED> {};
template<> struct MsgTraits<WM_DWMCOMPOSITIONCHANGED> : MsgTraits<WM_THEMECHANGED> {};
template<> struct MsgTraits<WM_DWMCOLORIZATIONCOLORCHANGED> : MsgTraits<WM_THEMECHANGED> {};

// --- MessageList & DispatchMessages ---

template<UINT... Messages>
struct MessageList {
    template<UINT... Other>
    constexpr auto operator+(MessageList<Other...>) const noexcept -> MessageList<Messages..., Other...> {
        return {};
    }
};

using DefaultMessages = MessageList<
    WM_NCCREATE, WM_CREATE, WM_CLOSE, WM_DESTROY, WM_NCDESTROY,
    WM_PAINT, WM_NCPAINT, WM_ERASEBKGND, WM_PRINTCLIENT, WM_SETREDRAW,
    WM_SIZE, WM_SIZING, WM_EXITSIZEMOVE, WM_MOVE, WM_MOVING, WM_GETMINMAXINFO,
    WM_WINDOWPOSCHANGING, WM_WINDOWPOSCHANGED, WM_NCCALCSIZE, WM_NCHITTEST,
    WM_DPICHANGED, WM_SHOWWINDOW,
    WM_MOUSEMOVE, WM_MOUSELEAVE, WM_MOUSEHOVER,
    WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK,
    WM_RBUTTONDOWN, WM_RBUTTONUP, WM_RBUTTONDBLCLK,
    WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MOUSEWHEEL, WM_MOUSEHWHEEL,
    WM_SETCURSOR, WM_CAPTURECHANGED,
    WM_POINTERDOWN, WM_POINTERUPDATE, WM_POINTERUP, WM_POINTERCAPTURECHANGED,
    WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP, WM_CHAR, WM_IME_COMPOSITION,
    WM_SETFOCUS, WM_KILLFOCUS, WM_ACTIVATE, WM_ENABLE, WM_GETDLGCODE,
    WM_COMMAND, WM_SYSCOMMAND, WM_NOTIFY, WM_DRAWITEM, WM_MEASUREITEM,
    WM_CTLCOLORSTATIC, WM_CTLCOLOREDIT, WM_CTLCOLORBTN,
    WM_HSCROLL, WM_VSCROLL, WM_TIMER, WM_WINAND_RUNTIME_EVENT,
    WM_SETFONT, WM_GETFONT, WM_SETTEXT, WM_CONTEXTMENU, //WM_DROPFILES,
    WM_THEMECHANGED, WM_SETTINGCHANGE, WM_SYSCOLORCHANGE, WM_DWMCOMPOSITIONCHANGED, WM_DWMCOLORIZATIONCOLORCHANGED
>;

template<UINT... Messages, class Impl>
std::optional<LRESULT> DispatchMessages(Impl& impl, CWnd window, UINT message,
                                        WPARAM word, LPARAM data) noexcept {
    std::optional<LRESULT> result;
    const auto dispatch = [&]<UINT Id>() noexcept {
        if constexpr (MsgTraits<Id>::template CanHandle<Impl>) {
            if (message == Id) {
                result = MsgTraits<Id>::Dispatch(impl, window, word, data);
                return result.has_value();
            }
        }
        return false;
    };
    if ((dispatch.template operator()<Messages>() || ...)) return result;
    return std::nullopt;
}

template<class Impl, UINT... Messages>
std::optional<LRESULT> DispatchMessages(Impl& impl, CWnd window, UINT message,
                                        WPARAM word, LPARAM data,
                                        MessageList<Messages...> = {}) noexcept {
    return DispatchMessages<Messages...>(impl, window, message, word, data);
}

} // namespace winand::framework
