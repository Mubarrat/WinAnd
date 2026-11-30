#pragma once

#include "theme.h"
#include "window_impl.h"

#include <dwmapi.h>

namespace winand::devtools {

template<class TWnd, class Messages = DefaultMessages>
class CThemedWndImpl : public CWndImpl<TWnd, Messages> {
public:
    ThemeMode CurrentTheme() const noexcept { return mode_; }
    bool IsDarkTheme() const noexcept { return mode_ == ThemeMode::Dark; }

protected:
    CThemedWndImpl() noexcept = default;

    // Derived classes simply call these base methods (or omit their own override to get them automatically)
    template<class Self>
    LRESULT OnCreate(this Self& self, CWnd window, const CREATESTRUCTW&) noexcept {
        self.ApplyTheme(window);
        return 0;
    }

    template<class Self>
    void OnThemeChanged(this Self& self, CWnd window) noexcept {
        self.ApplyTheme(window);
    }

    void OnDpiChanged(CWnd window, UINT, UINT, const RECT& bounds) noexcept {
        ::SetWindowPos(window.handle, nullptr, bounds.left, bounds.top,
                       bounds.right - bounds.left, bounds.bottom - bounds.top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
    }

    bool OnEraseBackground(CWnd window, HDC dc) noexcept {
        RECT bounds{};
        if (!::GetClientRect(window.handle, &bounds)) return false;
        OnPaint(window, dc, bounds);
        return true;
    }

    void OnPaint(CWnd, HDC dc, const RECT& dirty) noexcept {
        ::SetDCBrushColor(dc, WindowBackground(mode_));
        ::FillRect(dc, &dirty, static_cast<HBRUSH>(::GetStockObject(DC_BRUSH)));
    }

    template<class Self>
    void ApplyTheme(this Self& self, CWnd window) noexcept {
        self.mode_ = QuerySystemTheme();
        const bool high_contrast = self.mode_ == ThemeMode::HighContrast;
        const BOOL dark_attr = self.IsDarkTheme();
        ::DwmSetWindowAttribute(window.handle, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_attr, sizeof(dark_attr));

        const DWM_SYSTEMBACKDROP_TYPE backdrop = high_contrast
            ? DWMSBT_NONE
            : DWMSBT_MAINWINDOW;
        ::DwmSetWindowAttribute(window.handle, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));

        ::RedrawWindow(window.handle, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_NOCHILDREN);
    }

private:
    template<UINT> friend struct MsgTraits;
    ThemeMode mode_ = ThemeMode::Light;
};

} // namespace winand::devtools
