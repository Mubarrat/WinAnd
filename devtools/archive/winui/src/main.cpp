#include <windows.h>

#include <MddBootstrap.h>
#include <shellapi.h>
#include <memory>
#include <functional>
#undef GetCurrentTime
#include "main_window.h"
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.XamlTypeInfo.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Text.h>

namespace winand::devtools {
namespace {

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ui = xaml::Controls;
using winrt::hstring;

struct WorkbenchApplication : xaml::ApplicationT<WorkbenchApplication, xaml::Markup::IXamlMetadataProvider> {
    explicit WorkbenchApplication(std::function<void()> launch) : launch_(std::move(launch)) {}

    void OnLaunched(xaml::LaunchActivatedEventArgs const&) { launch_(); }

    xaml::Markup::IXamlType GetXamlType(winrt::Windows::UI::Xaml::Interop::TypeName const& type) {
        return provider_.GetXamlType(type);
    }
    xaml::Markup::IXamlType GetXamlType(hstring const& name) {
        return provider_.GetXamlType(name);
    }
    winrt::com_array<xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions() {
        return provider_.GetXmlnsDefinitions();
    }

private:
    xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider provider_;
    std::function<void()> launch_;
};

int RunWorkbench(const wchar_t*& step) {
    step = L"Start WinUI";
    std::filesystem::path target;
    bool opaque = false;
    int count = 0;
    if (auto args = ::CommandLineToArgvW(::GetCommandLineW(), &count)) {
        const std::unique_ptr<void, decltype(&::LocalFree)> arguments(args, ::LocalFree);
        for (int index = 1; index < count; ++index) {
            if (std::wstring_view(args[index]) == L"--opaque") opaque = true;
            else if (target.empty()) target = args[index];
        }
    }

    xaml::Application app{nullptr};
    std::unique_ptr<CMainWindow> window;
    std::exception_ptr initialization_error;
    const auto launch = [&] {
        try {
            step = L"Load WinUI resources";
            app.Resources().MergedDictionaries().Append(ui::XamlControlsResources{});
            xaml::ResourceDictionary compact;
            compact.Source(winrt::Windows::Foundation::Uri{L"ms-appx:///Microsoft.UI.Xaml/DensityStyles/Compact.xaml"});
            app.Resources().MergedDictionaries().Append(compact);

            step = L"Create the WinUI window";
            window = std::make_unique<CMainWindow>(opaque);
            if (!target.empty()) window->OpenTarget(target);
            step = L"Activate the WinUI window";
            window->Show();
        } catch (...) {
            initialization_error = std::current_exception();
            if (app) app.Exit();
            else ::PostQuitMessage(1);
        }
    };
    xaml::Application::Start([&](auto const&) {
        step = L"Create the WinUI application";
        app = winrt::make<WorkbenchApplication>(launch).as<xaml::Application>();
    });

    if (initialization_error) std::rethrow_exception(initialization_error);
    return 0;
}

} // namespace
} // namespace winand::devtools

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const wchar_t* step = L"Initialize Windows App Runtime 1.8";
    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        winrt::check_hresult(::MddBootstrapInitialize(0x00010008, nullptr, PACKAGE_VERSION{}));
        struct Runtime { ~Runtime() { ::MddBootstrapShutdown(); } } runtime;
        return winand::devtools::RunWorkbench(step);
    } catch (const winrt::hresult_error& error) {
        const auto message = std::wstring{step} + L"\n" + error.message().c_str();
        ::MessageBoxW(nullptr, message.c_str(), L"WinAnd Developer Tools", MB_OK | MB_ICONERROR);
    } catch (...) {
        ::MessageBoxW(nullptr, L"Could not start the WinUI workbench.", L"WinAnd Developer Tools", MB_OK | MB_ICONERROR);
    }
    return 1;
}
