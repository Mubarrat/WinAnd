#include "window.h"
#undef GetCurrentTime
#include "desktop_wnd_source.h"

#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Microsoft.UI.Interop.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Foundation.h>
#include <cwchar>

namespace winand::devtools {
namespace xaml = winrt::Microsoft::UI::Xaml;

CDesktopWndSource::~CDesktopWndSource() { Close(); }

void CDesktopWndSource::Attach(CWnd parent) {
    if (source_ || !::IsWindow(parent.handle)) throw winrt::hresult_invalid_argument();
    xaml::Hosting::DesktopWindowXamlSource source;
    try {
        source.Initialize(winrt::Microsoft::UI::GetWindowIdFromWindow(parent.handle));
    } catch (...) {
        try { source.Close(); } catch (...) {}
        throw;
    }
    source_ = std::move(source);
    parent_ = parent;
    if (const auto module = ::GetModuleHandleW(L"Microsoft.UI.Windowing.Core.dll"))
        pre_translate_ = reinterpret_cast<PreTranslate>(::GetProcAddress(module, "ContentPreTranslateMessage"));
}

void CDesktopWndSource::Close() noexcept {
    try { if (source_) source_.Close(); } catch (...) {}
    source_ = nullptr;
    parent_ = CWnd{};
    size_ = {};
    pre_translate_ = nullptr;
}

void CDesktopWndSource::Show(int command) noexcept {
    if (!source_) return;
    parent_.Show(command);
    Resize();
}

bool CDesktopWndSource::FilterMessage(const MSG& message) const noexcept {
    return pre_translate_ && pre_translate_(&message) != FALSE;
}

xaml::UIElement CDesktopWndSource::Content() const { return source_.Content(); }
void CDesktopWndSource::Content(const xaml::UIElement& value) { source_.Content(value); }
xaml::Media::SystemBackdrop CDesktopWndSource::SystemBackdrop() const { return source_.SystemBackdrop(); }
void CDesktopWndSource::SystemBackdrop(const xaml::Media::SystemBackdrop& value) { source_.SystemBackdrop(value); }

void CDesktopWndSource::Resize() noexcept {
    RECT bounds{};
    if (!source_ || !parent_.handle || !::GetClientRect(parent_.handle, &bounds)) return;

    const LONG width = bounds.right - bounds.left;
    const LONG height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0 ||
        (width == size_.cx && height == size_.cy)) return;

    try {
        source_.SiteBridge().MoveAndResize({0, 0, width, height});
        size_ = {width, height};
    } catch (const winrt::hresult_error& failure) {
        wchar_t message[96]{};
        swprintf_s(message, L"WinAnd DevTools: island resize failed (HRESULT 0x%08lX).\n",
                   static_cast<unsigned long>(failure.code().value));
        ::OutputDebugStringW(message);
    } catch (...) {
        ::OutputDebugStringW(L"WinAnd DevTools: unexpected island resize failure.\n");
    }
}

} // namespace winand::devtools
