#pragma once
#include <unknwn.h>
#include "workbench_view_model.h"
#include <winrt/Microsoft.UI.Xaml.Controls.h>

namespace winand::devtools {

class CMainWindow final {

public:
    explicit CMainWindow(bool opaque);
    CMainWindow(const CMainWindow&) = delete;
    CMainWindow& operator=(const CMainWindow&) = delete;
    ~CMainWindow();

    void OpenTarget(const std::filesystem::path& path);
    void Show();

private:
    void BuildContent();

    void ShowStatus(const std::wstring& status) noexcept;

    void RenderCapture() noexcept;

    void RefreshSelection() noexcept;

    void OpenPicker() noexcept;

    void PollLive() noexcept;

    bool opaque_;
    winrt::Microsoft::UI::Xaml::Window window_{nullptr};
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
    winrt::event_token closed_{}, tick_{};
    winrt::Microsoft::UI::Xaml::FrameworkElement::ActualThemeChanged_revoker theme_changed_;
    winrt::Microsoft::UI::Xaml::Controls::NavigationView navigation_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem overview_item_{nullptr}, events_item_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel overview_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::ListView timeline_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::InfoBar failure_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock metrics_{nullptr}, pipeline_{nullptr}, timeline_title_{nullptr}, selected_{nullptr}, status_{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button jump_{nullptr};
    WorkbenchViewModel model_;
};
} // namespace winand::devtools
