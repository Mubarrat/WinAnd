#include "framework_session.h"
#include "window_impl.h"
#include "work_queue.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <imm.h>
#include <objbase.h>
#include <shellapi.h>
#include <wrl/client.h>

namespace winand::framework {
namespace {

using Microsoft::WRL::ComPtr;
using winand::framework::Session;
constexpr wchar_t window_class[] = L"WinAnd.NativeHost.V1";
constexpr UINT runtime_ready_event = 1;
constexpr UINT frame_ready_event = 2;
constexpr UINT runtime_failed_event = 3;

enum class WorkKind { Input, Activity, Surface };

struct WorkItem {
    WorkKind kind = WorkKind::Input;
    WinAndInputV1 input{};
    WinAndActivityV1 activity = WinAndActivityV1::Resume;
    WinAndSurfaceV1 surface{};
    bool has_surface = false;
};

class NativeHost final : public CWndImpl<CWnd> {
public:
    static constexpr const wchar_t* GetWndClassName() noexcept { return window_class; }

    explicit NativeHost(Session& session) : session_(session) {}
    ~NativeHost() {
        if (handle) ::DestroyWindow(handle);
        if (worker_.joinable()) {
            RequestStop();
            worker_.join();
        }
        if (module_) ::UnregisterClassW(window_class, module_);
        if (icon_) DestroyIcon(icon_);
    }

    HRESULT InitializeWindow(const wchar_t* executable) {
        UINT icon_resource = 0;
        PrivateExtractIconsW(executable, 0, 256, 256, &icon_, &icon_resource, 1, LR_DEFAULTCOLOR);
        if (!icon_)
            ExtractIconExW(executable, 0, &icon_, nullptr, 1);
        const auto title = std::filesystem::path(executable).stem().wstring();
        if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, window_class, &module_))
            return HRESULT_FROM_WIN32(::GetLastError());
        const bool created = Create(module_, title.c_str(), 1024, 768);
        if (!created) {
            const auto error = ::GetLastError();
            return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
        }
        event_window_.store(handle, std::memory_order_release);
        const auto icon = icon_ ? icon_ : ::LoadIconW(nullptr, IDI_APPLICATION);
        Window().SendMessage(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        Window().SendMessage(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        Window().Show(SW_SHOWNORMAL);
        UpdateWindow(handle);
        return S_OK;
    }

    HRESULT InitializeGraphics() {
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
            FAILED(result = composition_->CreateEffectGroup(&opacity_effect_)) ||
            FAILED(result = opacity_effect_->SetOpacity(0.0f)) ||
            FAILED(result = composition_->CreateTargetForHwnd(handle, TRUE, &target_)) ||
            FAILED(result = composition_->CreateVisual(&visual_)) ||
            FAILED(result = visual_->SetContent(swap_chain_.Get())) ||
            FAILED(result = visual_->SetEffect(opacity_effect_.Get())) ||
            FAILED(result = target_->SetRoot(visual_.Get())) ||
            FAILED(result = composition_->Commit()))
            return result;

        AttachSurface();
        return S_OK;
    }

    int Run(const WinAndGuestV1& guest, std::wstring& error) {
        try {
            worker_ = std::thread([this, &guest] { RuntimeMain(guest); });
        } catch (const std::system_error& failure) {
            error = L"Cannot start the Android runtime worker (error " +
                std::to_wstring(failure.code().value()) + L").";
            return failure.code().value() ? failure.code().value() : ERROR_NOT_ENOUGH_MEMORY;
        }
        // ART does not need the host swap chain until it draws its first frame.
        // Create it on the window thread while the runtime worker starts ART.
        const auto graphics = InitializeGraphics();
        if (FAILED(graphics)) {
            RequestStop();
            worker_.join();
            error = L"Cannot initialize DirectComposition for the Android application window.";
            return graphics;
        }
        Window().Show(SW_SHOW);
        MSG message{};
        int message_result = 0;
        while (!closed_) {
            const auto status = GetMessageW(&message, nullptr, 0, 0);
            if (status <= 0) {
                if (status == 0)
                    PostQuitMessage(static_cast<int>(message.wParam));
                message_result = status < 0 ? static_cast<int>(GetLastError()) : 0;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        RequestStop();
        if (worker_.joinable()) worker_.join();
        {
            std::lock_guard lock(work_mutex_);
            if (!worker_error_.empty()) error = worker_error_;
        }
        if (result_) return result_;
        return message_result;
    }

private:
    void AttachSurface() {
        const WinAndSurfaceV1 surface{handle, device_.Get(), swap_chain_.Get(), width_, height_};
        attached_ = true;
        QueueSurface(&surface);
    }

    void QueueWork(WorkItem item) {
        bool accepted = false;
        const bool wake = item.kind == WorkKind::Input;
        {
            std::lock_guard lock(work_mutex_);
            if (stop_requested_) return;
            accepted = work_queue_.Push(std::move(item), [](const WorkItem& candidate) {
                return candidate.kind == WorkKind::Input &&
                    candidate.input.kind == WinAndInputKindV1::PointerMove;
            });
            if (accepted && wake) wake_requested_ = true;
        }
        if (!accepted) {
            SetWorkerFailure(ERROR_NOT_ENOUGH_MEMORY,
                L"The Android runtime work queue is full; an ordered input or lifecycle event was rejected.");
            return;
        }
        work_ready_.notify_all();
    }

    void QueueSurface(const WinAndSurfaceV1* surface) {
        WorkItem item;
        item.kind = WorkKind::Surface;
        item.has_surface = surface != nullptr;
        if (surface) item.surface = *surface;
        QueueWork(std::move(item));
    }

    void RequestFrame() {
        {
            std::lock_guard lock(work_mutex_);
            if (stop_requested_) return;
            frame_requested_.Request();
        }
        // RuntimeMain and wake_worker_ wait on this condition variable with
        // different predicates. Wake both so the eligible frame worker can't
        // be left asleep when the Looper worker receives the notification.
        work_ready_.notify_all();
    }

    void RequestStop() {
        {
            std::lock_guard lock(work_mutex_);
            stop_requested_ = true;
            wake_requested_ = true;
        }
        work_ready_.notify_all();
    }

    bool PostRuntimeEvent(UINT event) noexcept {
        const auto target = event_window_.load(std::memory_order_acquire);
        if (target && !PostMessageW(target, WM_WINAND_RUNTIME_EVENT, event, 0)) {
            return false;
        }
        return target != nullptr;
    }

    void SetWorkerFailure(int status, std::wstring message) {
        {
            std::lock_guard lock(work_mutex_);
            worker_status_ = status ? status : ERROR_GEN_FAILURE;
            worker_error_ = std::move(message);
        }
        PostRuntimeEvent(runtime_failed_event);
    }

    void RuntimeMain(const WinAndGuestV1& guest) noexcept {
        try {
            std::wstring error;
            const auto started = session_.Start(guest, error);
            if (started) {
                SetWorkerFailure(started, error.empty()
                    ? L"The Android runtime could not start." : std::move(error));
                session_.Stop();
                return;
            }
            if (session_.SupportsWake()) {
                wake_worker_ = std::thread([this] {
                    for (;;) {
                        {
                            std::unique_lock lock(work_mutex_);
                            work_ready_.wait(lock, [this] { return stop_requested_ || wake_requested_; });
                            if (stop_requested_ && !wake_requested_) return;
                            wake_requested_ = false;
                        }
                        session_.Wake();
                        std::lock_guard lock(work_mutex_);
                        if (stop_requested_ && !wake_requested_) return;
                    }
                });
            }
            PostRuntimeEvent(runtime_ready_event);

            bool active = true;
            bool has_surface = false;
            for (;;) {
                std::deque<WorkItem> work;
                bool render = false;
                {
                    std::unique_lock lock(work_mutex_);
                    work_ready_.wait(lock, [this] {
                        return stop_requested_ || frame_requested_.pending() || !work_queue_.empty();
                    });
                    if (stop_requested_) break;
                    work = work_queue_.TakeAll();
                    render = frame_requested_.Consume();
                }
                for (const auto& item : work) {
                    switch (item.kind) {
                    case WorkKind::Input:
                        session_.Input(item.input);
                        render = true;
                        break;
                    case WorkKind::Activity:
                        active = item.activity == WinAndActivityV1::Resume;
                        session_.Activity(item.activity);
                        if (active) render = true;
                        break;
                    case WorkKind::Surface:
                        has_surface = item.has_surface;
                        session_.Surface(has_surface ? &item.surface : nullptr);
                        if (has_surface) render = true;
                        break;
                    }
                }
                if (!render || !active || !has_surface) continue;

                WinAndFrameV1 frame{};
                const auto status = session_.Frame(frame);
                if (status) {
                    SetWorkerFailure(status, L"The Android frame callback failed (error " +
                        std::to_wstring(static_cast<unsigned long>(status)) + L").");
                    break;
                }
                if (!frame.pixels || !frame.width || !frame.height) {
                    if (session_.SupportsWake()) RequestFrame();
                    continue;
                }
                const auto bytes = static_cast<std::uint64_t>(frame.row_bytes) * frame.height;
                if (frame.format != WinAndPixelFormatV1::Bgra8 ||
                    frame.row_bytes < static_cast<std::uint64_t>(frame.width) * 4 ||
                    bytes > 256ULL * 1024 * 1024 || frame.byte_count < bytes) {
                    SetWorkerFailure(ERROR_INVALID_DATA,
                        L"The Android engine returned an invalid frame buffer.");
                    break;
                }
                {
                    std::lock_guard lock(work_mutex_);
                    pending_frame_ = frame;
                    frame_available_ = true;
                    frame_acknowledged_ = false;
                }
                if (!PostRuntimeEvent(frame_ready_event)) {
                    SetWorkerFailure(ERROR_INVALID_WINDOW_HANDLE,
                        L"The Android frame could not be handed to the Win32 host window.");
                    break;
                }
                bool stop_after_ack = false;
                {
                    std::unique_lock lock(work_mutex_);
                    work_ready_.wait(lock, [this] {
                        return stop_requested_ || frame_acknowledged_;
                    });
                    stop_after_ack = stop_requested_;
                    if (!stop_after_ack) {
                        frame_available_ = false;
                        pending_frame_ = {};
                    }
                }
                if (stop_after_ack) break;
                // The next call blocks in Android's main Looper until the
                // framework's next display vsync. V1 engines keep the legacy
                // host timer as their frame source.
                if (session_.SupportsWake()) RequestFrame();
            }
        } catch (const std::exception&) {
            SetWorkerFailure(ERROR_UNHANDLED_EXCEPTION, L"Android runtime worker failed unexpectedly.");
        } catch (...) {
            SetWorkerFailure(ERROR_UNHANDLED_EXCEPTION, L"Android runtime worker failed unexpectedly.");
        }
        {
            std::lock_guard lock(work_mutex_);
            stop_requested_ = true;
            wake_requested_ = false;
        }
        work_ready_.notify_all();
        if (wake_worker_.joinable()) wake_worker_.join();
        session_.Surface(nullptr);
        session_.Stop();
    }

    template<UINT> friend struct winand::framework::MsgTraits;

    void OnPaint(CWnd, HDC dc, const RECT&) {
        RECT bounds{};
        GetClientRect(handle, &bounds);
        const auto background = CreateSolidBrush(RGB(250, 250, 250));
        FillRect(dc, &bounds, background);
        DeleteObject(background);
        constexpr int icon_size = 256;
        const int x = (bounds.right - icon_size) / 2;
        const int y = (bounds.bottom - icon_size) / 2;
        if (icon_) {
            const auto circle = CreateEllipticRgn(x, y, x + icon_size, y + icon_size);
            const int saved = SaveDC(dc);
            if (circle && saved) {
                SelectClipRgn(dc, circle);
                DrawIconEx(dc, x, y, icon_, icon_size, icon_size, 0, nullptr, DI_NORMAL);
                RestoreDC(dc, saved);
            }
            if (circle)
                DeleteObject(circle);
        }
    }

    void OnDestroy(CWnd window) {
        KillTimer(window.handle, 1);
        KillTimer(window.handle, 2);
        event_window_.store(nullptr, std::memory_order_release);
        RequestStop();
        active_ = false;
        runtime_ready_ = false;
        attached_ = false;
        closed_ = true;
    }

    void OnActivate(CWnd, UINT state, bool, HWND) {
        if (!attached_) return;
        const bool active = state != WA_INACTIVE;
        if (active == active_) return;
        active_ = active;
        WorkItem item;
        item.kind = WorkKind::Activity;
        item.activity = active ? WinAndActivityV1::Resume : WinAndActivityV1::Pause;
        QueueWork(std::move(item));
    }

    void OnSize(CWnd, UINT type, int width, int height) {
        if (!attached_) return;
        minimized_ = type == SIZE_MINIMIZED;
        if (minimized_ || !width || !height || (static_cast<UINT>(width) == width_ && static_cast<UINT>(height) == height_)) return;
        QueueSurface(nullptr);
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
        if (id == 1 && !minimized_) RequestFrame();
        else if (id == 2 && fade_started_) UpdateFade();
    }

    void OnRuntimeEvent(CWnd, UINT event) {
        if (event == runtime_ready_event) {
            runtime_ready_ = true;
            if (!session_.SupportsWake() && !SetTimer(handle, 1, 16, nullptr)) {
                SetWorkerFailure(GetLastError() ? static_cast<int>(GetLastError()) : ERROR_INVALID_FUNCTION,
                    L"Cannot start the software frame timer.");
            }
            return;
        }
        if (event == runtime_failed_event) {
            {
                std::lock_guard lock(work_mutex_);
                result_ = worker_status_ ? worker_status_ : ERROR_GEN_FAILURE;
            }
            if (handle) ::DestroyWindow(handle);
            return;
        }
        if (event != frame_ready_event) return;

        WinAndFrameV1 frame{};
        bool has_frame = false;
        {
            std::lock_guard lock(work_mutex_);
            frame = pending_frame_;
            has_frame = frame_available_;
        }
        if (!has_frame) return;
        // A resize can complete while the runtime thread is finishing a frame
        // for the previous surface. Drop that stale frame and let the next
        // timer request render at the current dimensions.
        if (attached_ && !minimized_ && frame.width == width_ && frame.height == height_) {
            result_ = UploadFrame(frame);
        }
        // UpdateSubresource has copied the borrowed Android pixel buffer into
        // the DXGI back buffer. Release the runtime thread before the vsynced
        // swap-chain Present can wait for the next display refresh.
        {
            std::lock_guard lock(work_mutex_);
            frame_acknowledged_ = true;
        }
        // The same condition variable also serves the Looper wake worker.
        work_ready_.notify_all();
        if (!result_ && attached_ && !minimized_ && frame.width == width_ && frame.height == height_) {
            if (!fade_started_) {
                first_frame_tick_ = GetTickCount64();
                fade_started_ = true;
                if (!SetTimer(handle, 2, 16, nullptr)) {
                    result_ = GetLastError() ? static_cast<int>(GetLastError()) : ERROR_INVALID_FUNCTION;
                }
            }
            UpdateFade();
        }
        if (!result_) {
            if (attached_ && !minimized_ && frame.width == width_ && frame.height == height_) {
                const auto presented = swap_chain_->Present(1, 0);
                if (FAILED(presented)) result_ = presented;
            }
        }
        if (result_ && handle) ::DestroyWindow(handle);
    }

    int UploadFrame(const WinAndFrameV1& frame) {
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

    void UpdateFade() {
        const auto elapsed = GetTickCount64() - first_frame_tick_;
        frame_opacity_ = std::min(1.0f, static_cast<float>(elapsed) / 240.0f);
        if (FAILED(opacity_effect_->SetOpacity(frame_opacity_)) ||
            FAILED(composition_->Commit())) {
            result_ = E_FAIL;
            if (handle) ::DestroyWindow(handle);
            return;
        }
        if (frame_opacity_ >= 1.0f && handle) KillTimer(handle, 2);
    }

    void SendInput(WinAndInputKindV1 kind, POINT point, int value, UINT flags) {
        if (!attached_ || !runtime_ready_) return;
        WorkItem item;
        item.kind = WorkKind::Input;
        item.input = {kind, point.x, point.y, value, flags};
        QueueWork(std::move(item));
    }

    void OnWheel(HWND window, POINT point, short delta, UINT flags, bool horizontal) {
        ScreenToClient(window, &point);
        SendInput(WinAndInputKindV1::Wheel, point, delta, flags | (horizontal ? 0x10000U : 0));
    }

    void OnMouseMove(CWnd, UINT flags, int x, int y) {
        last_pointer_ = {x, y};
        SendInput(WinAndInputKindV1::PointerMove, {x, y}, 0, flags);
    }

    void OnLButtonDown(CWnd window, UINT flags, int x, int y) {
        SetCapture(window.handle);
        pointer_capture_active_ = true;
        last_pointer_ = {x, y};
        SendButton(flags, x, y, 1);
    }
    void OnLButtonUp(CWnd window, UINT flags, int x, int y) {
        last_pointer_ = {x, y};
        pointer_capture_active_ = false;
        SendButton(flags, x, y, -1);
        if (GetCapture() == window.handle) ReleaseCapture();
    }
    void OnLButtonDblClk(CWnd window, UINT flags, int x, int y) {
        OnLButtonDown(window, flags, x, y);
    }
    void OnCaptureChanged(CWnd, HWND) {
        if (!pointer_capture_active_) return;
        pointer_capture_active_ = false;
        SendInput(WinAndInputKindV1::PointerButton, last_pointer_, 0, 0);
    }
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

    LRESULT OnImeComposition(CWnd window, WPARAM composition, LPARAM flags) {
        if (!(flags & GCS_RESULTSTR))
            return DefWindowProcW(window.handle, WM_IME_COMPOSITION, composition, flags);
        const auto context = ImmGetContext(window.handle);
        if (!context)
            return DefWindowProcW(window.handle, WM_IME_COMPOSITION, composition, flags);
        struct ImmContext final {
            HWND window;
            HIMC context;
            ~ImmContext() { ImmReleaseContext(window, context); }
        } context_guard{window.handle, context};
        const auto byte_count = ImmGetCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
        if (byte_count > 0 && byte_count <= 1024 * 1024 &&
            byte_count % sizeof(wchar_t) == 0) {
            try {
                std::wstring result(static_cast<std::size_t>(byte_count / sizeof(wchar_t)), L'\0');
                const auto copied = ImmGetCompositionStringW(context, GCS_RESULTSTR,
                    result.data(), static_cast<DWORD>(byte_count));
                if (copied == byte_count) {
                    for (const auto character : result)
                        SendInput(WinAndInputKindV1::Text, {}, static_cast<int>(character), 0);
                }
            } catch (...) {
            }
        }
        return DefWindowProcW(window.handle, WM_IME_COMPOSITION, composition, flags);
    }

    Session& session_;
    std::thread worker_;
    std::thread wake_worker_;
    std::atomic<HWND> event_window_{nullptr};
    std::mutex work_mutex_;
    std::condition_variable work_ready_;
    BoundedCoalescingQueue<WorkItem> work_queue_{4096};
    WinAndFrameV1 pending_frame_{};
    std::wstring worker_error_;
    int worker_status_ = 0;
    bool stop_requested_ = false;
    bool wake_requested_ = false;
    PendingFrameRequest frame_requested_;
    bool frame_available_ = false;
    bool frame_acknowledged_ = false;
    HINSTANCE module_ = nullptr;
    HICON icon_ = nullptr;
    bool attached_ = false;
    bool active_ = false;
    bool minimized_ = false;
    bool closed_ = false;
    bool runtime_ready_ = false;
    bool pointer_capture_active_ = false;
    POINT last_pointer_{};
    UINT width_ = 0;
    UINT height_ = 0;
    int result_ = 0;
    ULONGLONG first_frame_tick_ = 0;
    float frame_opacity_ = 0.0f;
    bool fade_started_ = false;
    ComPtr<ID3D11Device> device_;
    ComPtr<IDXGISwapChain1> swap_chain_;
    ComPtr<IDCompositionDevice> composition_;
    ComPtr<IDCompositionEffectGroup> opacity_effect_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> visual_;
};

} // namespace

int Session::RunWindow(const WinAndGuestV1& guest, std::wstring& error) {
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
    const auto status = window.InitializeWindow(guest.host_exe);
    if (FAILED(status)) {
        error = L"Cannot initialize the Win32 application window (HRESULT " +
            std::to_wstring(static_cast<unsigned>(status)) + L").";
        return status;
    }
    return window.Run(guest, error);
}

} // namespace winand::framework
