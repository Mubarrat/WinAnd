#include "framework_session.h"

#include "encoding.h"
#include "package_file.h"

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using winand::framework::Session;
constexpr wchar_t window_class[] = L"WinAnd.NativeHost.V1";

class NativeHost {
public:
    explicit NativeHost(Session& session) : session_(session) {}
    ~NativeHost() {
        if (attached_)
            session_.Surface(nullptr);
        if (window_)
            DestroyWindow(window_);
        if (registered_)
            UnregisterClassW(window_class, instance_);
        if (icon_)
            DestroyIcon(icon_);
    }

    HRESULT Initialize(const wchar_t* executable) {
        instance_ = GetModuleHandleW(nullptr);
        ExtractIconExW(executable, 0, &icon_, nullptr, 1);
        WNDCLASSW window{};
        window.lpfnWndProc = Procedure;
        window.hInstance = instance_;
        window.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window.hIcon = icon_ ? icon_ : LoadIconW(nullptr, IDI_APPLICATION);
        window.lpszClassName = window_class;
        registered_ = RegisterClassW(&window) != 0;
        if (!registered_ && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            return HRESULT_FROM_WIN32(GetLastError());
        const auto title = std::filesystem::path(executable).stem().wstring();
        window_ = CreateWindowExW(0, window_class, title.c_str(), WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 1024, 768, nullptr, nullptr, instance_, this);
        if (!window_)
            return HRESULT_FROM_WIN32(GetLastError());

        auto result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, nullptr);
        if (FAILED(result))
            result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, nullptr);
        if (FAILED(result))
            return result;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(result = device_.As(&dxgi)) ||
            FAILED(result = dxgi->GetAdapter(&adapter)) ||
            FAILED(result = adapter->GetParent(IID_PPV_ARGS(&factory))))
            return result;

        RECT area{};
        GetClientRect(window_, &area);
        width_ = static_cast<UINT>(area.right);
        height_ = static_cast<UINT>(area.bottom);
        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = width_;
        description.Height = height_;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.Scaling = DXGI_SCALING_STRETCH;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        if (FAILED(result = factory->CreateSwapChainForComposition(device_.Get(), &description, nullptr, &swap_chain_)) ||
            FAILED(result = DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition_))) ||
            FAILED(result = composition_->CreateTargetForHwnd(window_, TRUE, &target_)) ||
            FAILED(result = composition_->CreateVisual(&visual_)) ||
            FAILED(result = visual_->SetContent(swap_chain_.Get())) ||
            FAILED(result = target_->SetRoot(visual_.Get())) ||
            FAILED(result = composition_->Commit()))
            return result;

        AttachSurface();
        return S_OK;
    }

    int Run() {
        if (!SetTimer(window_, 1, 16, nullptr))
            return GetLastError() ? static_cast<int>(GetLastError()) : ERROR_INVALID_FUNCTION;
        ShowWindow(window_, SW_SHOW);
        MSG message{};
        while (!closed_) {
            const auto status = GetMessageW(&message, nullptr, 0, 0);
            if (status <= 0) {
                if (status == 0)
                    PostQuitMessage(static_cast<int>(message.wParam));
                return status < 0 ? static_cast<int>(GetLastError()) : result_;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return result_;
    }

private:
    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM word, LPARAM data) {
        auto* host = reinterpret_cast<NativeHost*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(data);
            host = static_cast<NativeHost*>(creation->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(host));
        }
        return host ? host->Handle(window, message, word, data) : DefWindowProcW(window, message, word, data);
    }

    void AttachSurface() {
        const WinAndSurfaceV1 surface{window_, device_.Get(), swap_chain_.Get(), width_, height_};
        session_.Surface(&surface);
        attached_ = true;
    }

    LRESULT Handle(HWND window, UINT message, WPARAM word, LPARAM data) {
        if (message == WM_CLOSE) {
            DestroyWindow(window);
            return 0;
        }
        if (message == WM_DESTROY) {
            KillTimer(window, 1);
            if (active_) {
                session_.Activity(WinAndActivityV1::Pause);
                active_ = false;
            }
            if (attached_) {
                session_.Surface(nullptr);
                attached_ = false;
            }
            closed_ = true;
            window_ = nullptr;
            return 0;
        }
        if (!attached_)
            return DefWindowProcW(window, message, word, data);

        switch (message) {
        case WM_ACTIVATE: {
            const bool active = LOWORD(word) != WA_INACTIVE;
            if (active != active_) {
                active_ = active;
                session_.Activity(active ? WinAndActivityV1::Resume : WinAndActivityV1::Pause);
            }
            return 0;
        }
        case WM_SIZE: {
            const auto width = static_cast<UINT>(LOWORD(data));
            const auto height = static_cast<UINT>(HIWORD(data));
            minimized_ = word == SIZE_MINIMIZED;
            if (!minimized_ && width && height && (width != width_ || height != height_)) {
                session_.Surface(nullptr);
                attached_ = false;
                const auto resized = swap_chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
                if (FAILED(resized)) {
                    result_ = resized;
                    DestroyWindow(window);
                    return 0;
                }
                width_ = width;
                height_ = height;
                AttachSurface();
            }
            return 0;
        }
        case WM_TIMER:
            if (word == 1 && !minimized_ && (result_ = session_.Frame()) == 0) {
                const auto presented = swap_chain_->Present(1, 0);
                if (FAILED(presented))
                    result_ = presented;
            }
            if (result_)
                DestroyWindow(window);
            return 0;
        case WM_MOUSEMOVE:
            session_.Input({WinAndInputKindV1::PointerMove, GET_X_LPARAM(data), GET_Y_LPARAM(data), 0,
                            static_cast<std::uint32_t>(word)});
            return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: {
            const bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN;
            const int button = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ? 1 :
                               message == WM_RBUTTONDOWN || message == WM_RBUTTONUP ? 2 : 3;
            session_.Input({WinAndInputKindV1::PointerButton, GET_X_LPARAM(data), GET_Y_LPARAM(data),
                            down ? button : -button, static_cast<std::uint32_t>(word)});
            return 0;
        }
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
            POINT point{GET_X_LPARAM(data), GET_Y_LPARAM(data)};
            ScreenToClient(window, &point);
            const auto flags = static_cast<std::uint32_t>(GET_KEYSTATE_WPARAM(word));
            session_.Input({WinAndInputKindV1::Wheel, point.x, point.y, GET_WHEEL_DELTA_WPARAM(word),
                            flags | (message == WM_MOUSEHWHEEL ? 0x10000U : 0)});
            return 0;
        }
        case WM_KEYDOWN: case WM_KEYUP:
            session_.Input({WinAndInputKindV1::Key, 0, 0, static_cast<int>(word),
                            static_cast<std::uint32_t>(data)});
            return 0;
        case WM_CHAR:
            session_.Input({WinAndInputKindV1::Text, 0, 0, static_cast<int>(word), 0});
            return 0;
        }
        return DefWindowProcW(window, message, word, data);
    }

    Session& session_;
    HINSTANCE instance_ = nullptr;
    HWND window_ = nullptr;
    HICON icon_ = nullptr;
    bool registered_ = false;
    bool attached_ = false;
    bool active_ = false;
    bool minimized_ = false;
    bool closed_ = false;
    UINT width_ = 0;
    UINT height_ = 0;
    int result_ = 0;
    ComPtr<ID3D11Device> device_;
    ComPtr<IDXGISwapChain1> swap_chain_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
};

void Report(std::wstring_view error) {
    const auto stream = GetStdHandle(STD_ERROR_HANDLE);
    if (stream && stream != INVALID_HANDLE_VALUE) {
        const auto text = winand::encode_text(std::wstring(error) + L'\n', winand::Encoding::Utf8);
        DWORD written = 0;
        if (WriteFile(stream, text.data(), static_cast<DWORD>(text.size()), &written, nullptr))
            return;
    }
    DWORD session = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0)
        MessageBoxW(nullptr, std::wstring(error).c_str(), L"WinAnd", MB_OK | MB_ICONERROR);
}

int Launch(const WinAndGuestV1& guest) {
    if (!guest.runtime_folder || !guest.host_exe)
        return ERROR_INVALID_PARAMETER;
    struct ComApartment {
        HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~ComApartment() {
            if (SUCCEEDED(status))
                CoUninitialize();
        }
    } apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) {
        Report(L"Cannot initialize COM for the native Windows host.");
        return apartment.status;
    }
    const auto bionic_path = std::filesystem::path(guest.runtime_folder) / L"libbionic-win.dll";
    const auto bionic = LoadLibraryExW(bionic_path.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!bionic) {
        Report(L"Cannot load libbionic-win.dll (Windows error " + std::to_wstring(GetLastError()) + L").");
        return ERROR_MOD_NOT_FOUND;
    }
    struct BionicLifetime {
        HMODULE module;
        ~BionicLifetime() { FreeLibrary(module); }
    } lifetime{bionic};
    Session session;
    std::wstring error;
    if (const auto status = session.Start(guest, error)) {
        Report(error);
        return status;
    }
    NativeHost window(session);
    if (const auto status = window.Initialize(guest.host_exe); FAILED(status)) {
        Report(L"Cannot initialize the Win32 DirectComposition window (HRESULT " +
            std::to_wstring(static_cast<unsigned>(status)) + L").");
        return status;
    }
    return window.Run();
}

} // namespace

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchV1(
    HINSTANCE, const wchar_t* host, const wchar_t* folder, std::uint32_t count,
    const WinAndPackageV1* packages, int argc, const wchar_t* const* argv) {
    try {
        return Launch({host, folder, count, packages, argc, argv});
    } catch (const std::exception& error) {
        Report(winand::decode_text(error.what()));
        return ERROR_INVALID_DATA;
    }
}

extern "C" __declspec(dllexport) int WINAPI WinAndLaunchPackagesV1(
    HINSTANCE instance, const wchar_t* host, const wchar_t* folder, std::uint32_t count,
    const WinAndPackageV1* packages, int argc, const wchar_t* const* argv) {
    return WinAndLaunchV1(instance, host, folder, count, packages, argc, argv);
}

extern "C" __declspec(dllexport) int WINAPI WinAndLaunch(
    HINSTANCE instance, const wchar_t* host, const wchar_t* folder, int argc, const wchar_t* const* argv) {
    try {
        if (!host)
            return ERROR_INVALID_PARAMETER;
        const winand::PackageFile file(host);
        const auto overlay = winand::embedded_packages(file.bytes());
        std::vector<WinAndPackageV1> packages;
        for (const auto& package : overlay)
            packages.push_back({package.name.c_str(), package.bytes.data(), package.bytes.size()});
        if (packages.empty()) {
            Report(L"This executable contains no embedded Android package.");
            return ERROR_INVALID_DATA;
        }
        return WinAndLaunchV1(instance, host, folder, static_cast<std::uint32_t>(packages.size()),
                             packages.data(), argc, argv);
    } catch (const std::exception& error) {
        Report(winand::decode_text(error.what()));
        return ERROR_INVALID_DATA;
    }
}
