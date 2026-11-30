#include "framework_session.h"
#include "window.h"

#include <filesystem>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wrl/client.h>

namespace winand::framework {
namespace {

using Microsoft::WRL::ComPtr;
using winand::framework::Session;
constexpr wchar_t window_class[] = L"WinAnd.NativeHost.V1";

class NativeHost final : public CWnd {
public:
    explicit NativeHost(Session& session) : session_(session) {}
    ~NativeHost() override {
        Destroy();
        if (icon_) DestroyIcon(icon_);
    }

    HRESULT Initialize(const wchar_t* executable) {
        ExtractIconExW(executable, 0, &icon_, nullptr, 1);
        const auto title = std::filesystem::path(executable).stem().wstring();
        const auto created = Create(window_class, title.c_str(), icon_, WS_OVERLAPPEDWINDOW);
        if (FAILED(created)) return created;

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
        GetClientRect(Handle(), &area);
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
            FAILED(result = composition_->CreateTargetForHwnd(Handle(), TRUE, &target_)) ||
            FAILED(result = composition_->CreateVisual(&visual_)) ||
            FAILED(result = visual_->SetContent(swap_chain_.Get())) ||
            FAILED(result = target_->SetRoot(visual_.Get())) ||
            FAILED(result = composition_->Commit()))
            return result;

        AttachSurface();
        return S_OK;
    }

    int Run() {
        if (!SetTimer(Handle(), 1, 16, nullptr))
            return GetLastError() ? static_cast<int>(GetLastError()) : ERROR_INVALID_FUNCTION;
        ShowWindow(Handle(), SW_SHOW);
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
    void AttachSurface() {
        const WinAndSurfaceV1 surface{Handle(), device_.Get(), swap_chain_.Get(), width_, height_};
        session_.Surface(&surface);
        attached_ = true;
    }

    LRESULT OnMessage(HWND window, UINT message, WPARAM word, LPARAM data) override {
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
            return 0;
        }
        if (!attached_)
            return CWnd::OnMessage(window, message, word, data);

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
                    Destroy();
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
                Destroy();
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
        return CWnd::OnMessage(window, message, word, data);
    }

    Session& session_;
    HICON icon_ = nullptr;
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

} // namespace

int Session::RunWindow(const wchar_t* host_exe, std::wstring& error) {
    struct ComApartment {
        HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~ComApartment() {
            if (SUCCEEDED(status)) CoUninitialize();
        }
    } apartment;
    if (FAILED(apartment.status) && apartment.status != RPC_E_CHANGED_MODE) {
        error = L"Cannot initialize COM for the native Windows host.";
        return apartment.status;
    }
    NativeHost window(*this);
    const auto status = window.Initialize(host_exe);
    if (FAILED(status)) {
        error = L"Cannot initialize the Win32 DirectComposition window (HRESULT " +
            std::to_wstring(static_cast<unsigned>(status)) + L").";
        return status;
    }
    return window.Run();
}

} // namespace winand::framework
