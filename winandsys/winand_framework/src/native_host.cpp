#include "framework_session.h"
#include "startup_window.h"
#include "window_impl.h"

#include <filesystem>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <objbase.h>
#include <shellapi.h>
#include <wrl/client.h>

namespace winand::framework {
namespace {

using Microsoft::WRL::ComPtr;
using winand::framework::Session;
constexpr wchar_t window_class[] = L"WinAnd.NativeHost.V1";

class NativeHost final : public CWndImpl<CWnd> {
public:
    static constexpr const wchar_t* GetWndClassName() noexcept { return window_class; }

    explicit NativeHost(Session& session) : session_(session) {}
    ~NativeHost() {
        if (handle) ::DestroyWindow(handle);
        if (module_) ::UnregisterClassW(window_class, module_);
        if (icon_) DestroyIcon(icon_);
    }

    HRESULT Initialize(const wchar_t* executable, const RECT* placement) {
        ExtractIconExW(executable, 0, &icon_, nullptr, 1);
        const auto title = std::filesystem::path(executable).stem().wstring();
        if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, window_class, &module_))
            return HRESULT_FROM_WIN32(::GetLastError());
        const bool created = placement && placement->right > placement->left &&
                placement->bottom > placement->top
            ? Create(module_, title.c_str(), placement->left, placement->top,
                     placement->right - placement->left, placement->bottom - placement->top)
            : Create(module_, title.c_str(), 1024, 768);
        if (!created) {
            const auto error = ::GetLastError();
            return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
        }
        const auto icon = icon_ ? icon_ : ::LoadIconW(nullptr, IDI_APPLICATION);
        Window().SendMessage(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        Window().SendMessage(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));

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
        GetClientRect(handle, &area);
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
            FAILED(result = composition_->CreateTargetForHwnd(handle, TRUE, &target_)) ||
            FAILED(result = composition_->CreateVisual(&visual_)) ||
            FAILED(result = visual_->SetContent(swap_chain_.Get())) ||
            FAILED(result = target_->SetRoot(visual_.Get())) ||
            FAILED(result = composition_->Commit()))
            return result;

        AttachSurface();
        return S_OK;
    }

    int Run() {
        if (!SetTimer(handle, 1, 16, nullptr))
            return GetLastError() ? static_cast<int>(GetLastError()) : ERROR_INVALID_FUNCTION;
        Window().Show(SW_SHOW);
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
        const WinAndSurfaceV1 surface{handle, device_.Get(), swap_chain_.Get(), width_, height_};
        session_.Surface(&surface);
        attached_ = true;
    }

    template<UINT> friend struct winand::framework::MsgTraits;

    void OnDestroy(CWnd window) {
        KillTimer(window.handle, 1);
        if (active_) {
            session_.Activity(WinAndActivityV1::Pause);
            active_ = false;
        }
        if (attached_) {
            session_.Surface(nullptr);
            attached_ = false;
        }
        closed_ = true;
    }

    void OnActivate(CWnd, UINT state, bool, HWND) {
        if (!attached_) return;
        const bool active = state != WA_INACTIVE;
        if (active == active_) return;
        active_ = active;
        session_.Activity(active ? WinAndActivityV1::Resume : WinAndActivityV1::Pause);
    }

    void OnSize(CWnd, UINT type, int width, int height) {
        if (!attached_) return;
        minimized_ = type == SIZE_MINIMIZED;
        if (minimized_ || !width || !height || (static_cast<UINT>(width) == width_ && static_cast<UINT>(height) == height_)) return;
        session_.Surface(nullptr);
        attached_ = false;
        const auto resized = swap_chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(resized)) {
            result_ = resized;
            if (handle) ::DestroyWindow(handle);
            return;
        }
        width_ = width;
        height_ = height;
        AttachSurface();
    }

    void OnTimer(CWnd, UINT_PTR id) {
        if (!attached_) return;
        if (id == 1 && !minimized_) {
            WinAndFrameV1 frame{};
            result_ = session_.Frame(frame);
            if (!result_ && frame.pixels) {
                result_ = Present(frame);
                if (!result_) {
                    const auto presented = swap_chain_->Present(1, 0);
                    if (FAILED(presented)) result_ = presented;
                }
            }
        }
        if (result_) ::DestroyWindow(handle);
    }

    int Present(const WinAndFrameV1& frame) {
        if (!frame.width || !frame.height || frame.format != WinAndPixelFormatV1::Bgra8 ||
            frame.width != width_ || frame.height != height_ ||
            frame.row_bytes < frame.width * 4ULL ||
            frame.height > UINT_MAX / frame.row_bytes ||
            frame.byte_count < static_cast<std::uint64_t>(frame.row_bytes) * frame.height)
            return ERROR_INVALID_DATA;

        ComPtr<ID3D11Texture2D> back_buffer;
        const auto result = swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
        if (FAILED(result)) return result;
        D3D11_TEXTURE2D_DESC description{};
        back_buffer->GetDesc(&description);
        if (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            description.Width != frame.width || description.Height != frame.height)
            return ERROR_INVALID_DATA;
        ComPtr<ID3D11DeviceContext> context;
        device_->GetImmediateContext(&context);
        if (!context) return ERROR_INVALID_HANDLE;
        context->UpdateSubresource(back_buffer.Get(), 0, nullptr, frame.pixels,
                                   frame.row_bytes, 0);
        return 0;
    }

    void SendInput(WinAndInputKindV1 kind, POINT point, int value, UINT flags) {
        if (!attached_) return;
        session_.Input({kind, point.x, point.y, value, flags});
    }

    void OnWheel(HWND window, POINT point, short delta, UINT flags, bool horizontal) {
        ScreenToClient(window, &point);
        SendInput(WinAndInputKindV1::Wheel, point, delta, flags | (horizontal ? 0x10000U : 0));
    }

    void OnMouseMove(CWnd, UINT flags, int x, int y) {
        SendInput(WinAndInputKindV1::PointerMove, {x, y}, 0, flags);
    }

    void OnLButtonDown(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, 1); }
    void OnLButtonUp(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, -1); }
    void OnRButtonDown(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, 2); }
    void OnRButtonUp(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, -2); }
    void OnMButtonDown(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, 3); }
    void OnMButtonUp(CWnd, UINT flags, int x, int y) { SendButton(flags, x, y, -3); }

    void SendButton(UINT flags, int x, int y, int button) {
        SendInput(WinAndInputKindV1::PointerButton, {x, y}, button, flags);
    }

    void OnMouseWheel(CWnd window, UINT flags, short delta, POINT point) {
        OnWheel(window.handle, point, delta, flags, false);
    }

    void OnMouseHWheel(CWnd window, UINT flags, short delta, POINT point) {
        OnWheel(window.handle, point, delta, flags, true);
    }

    void OnKeyDown(CWnd, UINT key, UINT repeat, UINT flags) { SendKey(key, repeat, flags); }
    void OnKeyUp(CWnd, UINT key, UINT repeat, UINT flags) { SendKey(key, repeat, flags); }

    void SendKey(UINT key, UINT repeat, UINT flags) {
        SendInput(WinAndInputKindV1::Key, {}, static_cast<int>(key), MAKELONG(repeat, flags));
    }

    void OnChar(CWnd, wchar_t text, UINT, UINT) {
        SendInput(WinAndInputKindV1::Text, {}, static_cast<int>(text), 0);
    }

    Session& session_;
    HINSTANCE module_ = nullptr;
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

int Session::RunWindow(const wchar_t* host_exe, std::wstring& error,
                       StartupWindow* startup_window) {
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
    const RECT placement = startup_window ? startup_window->Bounds() : RECT{};
    const auto status = window.Initialize(host_exe, &placement);
    if (FAILED(status)) {
        error = L"Cannot initialize the Win32 DirectComposition window (HRESULT " +
            std::to_wstring(static_cast<unsigned>(status)) + L").";
        return status;
    }
    if (startup_window)
        startup_window->Stop();
    return window.Run();
}

} // namespace winand::framework
