#include <windows.h>
#undef GetCurrentTime
#include "main_window.h"
#include "encoding.h"
#include "view/WorkbenchView.h"

#include <commdlg.h>
#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Windows.UI.ViewManagement.h>
#include <chrono>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Foundation.Collections.h>

namespace winand::devtools {
namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ui = xaml::Controls;
using winrt::hstring;

void CMainWindow::OpenTarget(const std::filesystem::path& path) {
    try {
        if (_wcsicmp(path.extension().c_str(), L".exe") == 0) {
            model_.Launch(path);
            timer_.Start();
        } else {
            model_.OpenCapture(path);
        }
        timeline_.SelectedIndex(-1);
        ShowStatus(model_.Status());
        RenderCapture();
    } catch (const std::exception& error) {
        ShowStatus(winand::decode_text(error.what()));
    }
}

CMainWindow::CMainWindow(bool opaque) : opaque_(opaque), window_() {
    window_.Title(L"WinAnd Developer Tools");
    window_.AppWindow().Resize({1240, 800});
    BuildContent();
    timer_ = window_.DispatcherQueue().CreateTimer();
    timer_.Interval(std::chrono::milliseconds(150));
    tick_ = timer_.Tick([this](auto const&, auto const&) { PollLive(); });
    closed_ = window_.Closed([this](auto const&, auto const&) { timer_.Stop(); });
}

CMainWindow::~CMainWindow() {
    timer_.Stop();
    timer_.Tick(tick_);
    window_.Closed(closed_);
}

void CMainWindow::Show() { window_.Activate(); }

void CMainWindow::BuildContent() {
    auto view = winrt::make<winrt::WinAnd::DevTools::implementation::WorkbenchView>();
    navigation_ = view.Navigation();
    const auto find = [this]<class Control>(const wchar_t* name) {
        return navigation_.FindName(name).as<Control>();
    };
    overview_item_ = find.operator()<ui::NavigationViewItem>(L"OverviewItem");
    events_item_ = find.operator()<ui::NavigationViewItem>(L"EventsItem");
    overview_ = find.operator()<ui::StackPanel>(L"OverviewPanel");
    metrics_ = find.operator()<ui::TextBlock>(L"Metrics");
    pipeline_ = find.operator()<ui::TextBlock>(L"Pipeline");
    failure_ = find.operator()<ui::InfoBar>(L"Failure");
    timeline_title_ = find.operator()<ui::TextBlock>(L"TimelineTitle");
    timeline_ = find.operator()<ui::ListView>(L"Timeline");
    selected_ = find.operator()<ui::TextBlock>(L"SelectedDetails");
    jump_ = find.operator()<ui::Button>(L"OpenFailureButton");
    status_ = find.operator()<ui::TextBlock>(L"CaptureStatus");

    find.operator()<ui::AppBarButton>(L"OpenCaptureButton").Click(
        [this](auto const&, auto const&) { OpenPicker(); });
    timeline_.SelectionChanged([this](auto const&, auto const&) { RefreshSelection(); });
    jump_.Click([this](auto const&, auto const&) {
        const auto& capture = model_.Capture();
        if (!capture.first_failure) return;
        navigation_.SelectedItem(events_item_);
        timeline_.SelectedIndex(static_cast<int>(*capture.first_failure));
        timeline_.ScrollIntoView(timeline_.SelectedItem());
    });
    navigation_.SelectionChanged([this](auto const&, ui::NavigationViewSelectionChangedEventArgs const& args) {
        const bool events = args.SelectedItem() == events_item_;
        overview_.Visibility(events ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
        timeline_title_.Text(events ? L"Events" : L"Event timeline");
    });
    navigation_.SelectedItem(overview_item_);
    if (opaque_) {
        using namespace winrt::Windows::UI::ViewManagement;
        view.Background(xaml::Media::SolidColorBrush{UISettings{}.GetColorValue(UIColorType::Background)});
    } else {
        window_.SystemBackdrop(xaml::Media::MicaBackdrop{});
    }
    window_.Content(view);
    using winrt::Microsoft::UI::Windowing::AppWindowTitleBar;
    using winrt::Microsoft::UI::Windowing::TitleBarTheme;
    if (AppWindowTitleBar::IsCustomizationSupported()) {
        const auto title_bar = window_.AppWindow().TitleBar();
        const auto sync_theme = [title_bar](const xaml::FrameworkElement& root, const auto&) {
            const auto theme = root.ActualTheme();
            title_bar.PreferredTheme(theme == xaml::ElementTheme::Dark ? TitleBarTheme::Dark :
                theme == xaml::ElementTheme::Light ? TitleBarTheme::Light : TitleBarTheme::UseDefaultAppMode);
        };
        theme_changed_ = view.ActualThemeChanged(winrt::auto_revoke, sync_theme);
        sync_theme(view, nullptr);
    }
    RenderCapture();
    ShowStatus(model_.Status());
}

void CMainWindow::ShowStatus(const std::wstring& status) noexcept {
    try { status_.Text(hstring{status}); } catch (...) {}
}

void CMainWindow::RenderCapture() noexcept {
    try {
        const auto& capture = model_.Capture();
        auto rows = winrt::single_threaded_observable_vector<winrt::Windows::Foundation::IInspectable>();
        for (const auto& event : capture.events) {
            std::wstring row = std::to_wstring(event.line) + L"   ";
            if (event.failure) row += L"Failure · ";
            row += event.message.substr(0, 240);
            rows.Append(winrt::box_value(hstring{row}));
        }
        const int previous = timeline_.SelectedIndex();
        timeline_.ItemsSource(rows);
        timeline_.SelectedIndex(previous >= 0 && static_cast<std::size_t>(previous) < capture.events.size()
            ? previous : capture.first_failure ? static_cast<int>(*capture.first_failure) : -1);
        metrics_.Text(hstring{L"Captured events  " + std::to_wstring(capture.events.size())});
        pipeline_.Text(hstring{model_.Pipeline()});
        jump_.IsEnabled(capture.first_failure.has_value());
        failure_.IsOpen(capture.first_failure.has_value());
        if (capture.first_failure)
            failure_.Message(hstring{capture.events[*capture.first_failure].message.substr(0, 240)});
        RefreshSelection();
    } catch (...) {
        ShowStatus(L"Could not display the selected capture.");
    }
}

void CMainWindow::RefreshSelection() noexcept {
    try {
        model_.Select(timeline_.SelectedIndex());
        selected_.Text(hstring{model_.SelectionDetails()});
    } catch (...) {}
}

void CMainWindow::OpenPicker() noexcept {
    wchar_t file[32768]{};
    OPENFILENAMEW picker{};
    picker.lStructSize = sizeof(picker);
    const auto native = window_.try_as<::IWindowNative>();
    if (!native || FAILED(native->get_WindowHandle(&picker.hwndOwner))) return;
    picker.lpstrFilter = L"Packaged applications\0*.exe\0Saved captures\0*.stderr;*.log;*.txt\0All files\0*.*\0";
    picker.lpstrFile = file;
    picker.nMaxFile = static_cast<DWORD>(std::size(file));
    picker.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    try { if (::GetOpenFileNameW(&picker)) OpenTarget(file); }
    catch (...) { ShowStatus(L"Could not open the selected capture."); }
}

void CMainWindow::PollLive() noexcept {
    try {
        if (model_.Poll()) {
            ShowStatus(model_.Status());
            RenderCapture();
        }
        if (!model_.Running()) timer_.Stop();
    } catch (...) {
        timer_.Stop();
        ShowStatus(L"Could not read live diagnostics.");
    }
}

} // namespace winand::devtools
