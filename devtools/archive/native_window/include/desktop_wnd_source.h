#pragma once

#include "window.h"
#include <winrt/Microsoft.UI.Xaml.Hosting.h>

namespace winand::devtools {

class CDesktopWndSource final {
public:
    CDesktopWndSource() = default;
    CDesktopWndSource(const CDesktopWndSource&) = delete;
    CDesktopWndSource& operator=(const CDesktopWndSource&) = delete;
    ~CDesktopWndSource();

    void Attach(CWnd parent);
    void Close() noexcept;
    void Show(int command) noexcept;
    void Resize() noexcept;
    bool FilterMessage(const MSG& message) const noexcept;

    explicit operator bool() const noexcept { return static_cast<bool>(source_); }
    winrt::Microsoft::UI::Xaml::UIElement Content() const;
    void Content(const winrt::Microsoft::UI::Xaml::UIElement& value);
    winrt::Microsoft::UI::Xaml::Media::SystemBackdrop SystemBackdrop() const;
    void SystemBackdrop(const winrt::Microsoft::UI::Xaml::Media::SystemBackdrop& value);

private:
    using PreTranslate = BOOL (WINAPI*)(const MSG*);
    CWnd parent_;
    SIZE size_{};
    PreTranslate pre_translate_ = nullptr;
    winrt::Microsoft::UI::Xaml::Hosting::DesktopWindowXamlSource source_{nullptr};
};

} // namespace winand::devtools
