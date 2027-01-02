#include "cw32_sdk.h"
#include "framework_session.h"
#include "work_queue.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <winuser.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <imm.h>
#include <objbase.h>

// Keep cw32's short facade names available next to W-suffixed SDK imports.
#ifdef GetMessage
#undef GetMessage
#endif
#ifdef MapVirtualKey
#undef MapVirtualKey
#endif
#ifdef PostMessage
#undef PostMessage
#endif
#ifdef ExtractIconEx
#undef ExtractIconEx
#endif

#include <chrono>
#include <numeric>

namespace {
constexpr UINT winand_runtime_event_message = WM_APP + 0x51;
}

namespace cw32 {

template<> struct MsgTraits<WM_SIZING> : PreviewMsgTraits<WM_SIZING> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, RECT& rect) { self.OnSizing(rect); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM, LPARAM data) noexcept {
        if constexpr (CanHandle<Self>)
            return self.OnSizing(*reinterpret_cast<RECT*>(data)) ? MsgResult::Handled(TRUE) : MsgResult::Unhandled();
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_EXITSIZEMOVE> : PreviewMsgTraits<WM_EXITSIZEMOVE> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self) { self.OnExitSizeMove(); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnExitSizeMove(); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_ACTIVATE> : PreviewMsgTraits<WM_ACTIVATE> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, UINT state) { self.OnActivate(state); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnActivate(LOWORD(word)); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_CAPTURECHANGED> : PreviewMsgTraits<WM_CAPTURECHANGED> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self) { self.OnCaptureChanged(); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnCaptureChanged(); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_MOUSELEAVE> : PreviewMsgTraits<WM_MOUSELEAVE> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self) { self.OnMouseLeave(); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnMouseLeave(); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<UINT Message> struct HostPointerMsgTraits : PreviewMsgTraits<Message> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, UINT id) { self.OnPointer(Message, id); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) {
            const auto result = self.OnPointer(Message, GET_POINTERID_WPARAM(word));
            return result ? MsgResult::Handled(*result) : MsgResult::Unhandled();
        }
        return MsgResult::Unhandled();
    }
};
template<> struct MsgTraits<WM_POINTERDOWN> : HostPointerMsgTraits<WM_POINTERDOWN> {};
template<> struct MsgTraits<WM_POINTERUPDATE> : HostPointerMsgTraits<WM_POINTERUPDATE> {};
template<> struct MsgTraits<WM_POINTERUP> : HostPointerMsgTraits<WM_POINTERUP> {};
template<> struct MsgTraits<WM_POINTERCAPTURECHANGED> : HostPointerMsgTraits<WM_POINTERCAPTURECHANGED> {};

template<> struct MsgTraits<WM_MOUSEHWHEEL> : PreviewMsgTraits<WM_MOUSEHWHEEL> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, UINT flags, short delta, POINT point) { self.OnMouseHWheel(flags, delta, point); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM data) noexcept {
        if constexpr (CanHandle<Self>) {
            self.OnMouseHWheel(LOWORD(word), GET_WHEEL_DELTA_WPARAM(word),
                POINT{static_cast<short>(LOWORD(data)), static_cast<short>(HIWORD(data))});
            return MsgResult::Handled();
        }
        return MsgResult::Unhandled();
    }
};

template<UINT Message> struct HostSystemKeyMsgTraits : PreviewMsgTraits<Message> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, Wnd* window, UINT key, UINT repeat, UINT flags) { self.OnSystemKey(Message, window, key, repeat, flags); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd* window, WPARAM word, LPARAM data) noexcept {
        if constexpr (CanHandle<Self>)
            return MsgResult::Handled(self.OnSystemKey(Message, window, static_cast<UINT>(word), LOWORD(data), HIWORD(data)));
        return MsgResult::Unhandled();
    }
};
template<> struct MsgTraits<WM_SYSKEYDOWN> : HostSystemKeyMsgTraits<WM_SYSKEYDOWN> {};
template<> struct MsgTraits<WM_SYSKEYUP> : HostSystemKeyMsgTraits<WM_SYSKEYUP> {};

template<> struct MsgTraits<WM_IME_COMPOSITION> : PreviewMsgTraits<WM_IME_COMPOSITION> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, WPARAM word, LPARAM data) { self.OnImeComposition(word, data); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM data) noexcept {
        if constexpr (CanHandle<Self>) return MsgResult::Handled(self.OnImeComposition(word, data));
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_TIMER> : PreviewMsgTraits<WM_TIMER> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, UINT_PTR id) { self.OnTimer(id); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnTimer(static_cast<UINT_PTR>(word)); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<WM_DPICHANGED> : PreviewMsgTraits<WM_DPICHANGED> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, const RECT& rect) { self.OnDpiChanged(rect); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM, LPARAM data) noexcept {
        if constexpr (CanHandle<Self>) { self.OnDpiChanged(*reinterpret_cast<const RECT*>(data)); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

template<> struct MsgTraits<winand_runtime_event_message> : PreviewMsgTraits<winand_runtime_event_message> {
    template<class Self> static constexpr bool CanHandle = requires(Self& self, UINT event) { self.OnRuntimeEvent(event); };
    template<class Self> static MsgResult Invoke(Self& self, Wnd*, WPARAM word, LPARAM) noexcept {
        if constexpr (CanHandle<Self>) { self.OnRuntimeEvent(static_cast<UINT>(word)); return MsgResult::Handled(); }
        return MsgResult::Unhandled();
    }
};

} // namespace cw32

namespace winand::framework {
namespace {

using winand::framework::Session;
constexpr UINT runtime_event_message = winand_runtime_event_message;
using HostMessages = decltype(cw32::DefaultMessages{} + cw32::MessageList<
    WM_SIZING, WM_EXITSIZEMOVE, WM_ACTIVATE, WM_CAPTURECHANGED, WM_MOUSELEAVE,
    WM_POINTERDOWN, WM_POINTERUPDATE, WM_POINTERUP, WM_POINTERCAPTURECHANGED,
    WM_MOUSEHWHEEL, WM_SYSKEYDOWN, WM_SYSKEYUP, WM_IME_COMPOSITION,
    runtime_event_message>{});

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

class NativeHost final : public cw32::WndImpl<HostMessages> {
public:
    static constexpr const wchar_t* ClassName() noexcept { return window_class; }
    static void ConfigureClass(cw32::WNDCLASSEXW& window_class_info) noexcept {
        window_class_info.hCursor = cw32::Cursor::Load(nullptr, IDC_ARROW);
    }
    explicit NativeHost(Session& session) : session_(session) {}
    ~NativeHost() {
        StopFramePacer();
        if (Handle()) Handle()->Destroy();
        if (worker_.joinable()) {
            RequestStop();
            worker_.join();
        }
        if (icon_) icon_->Destroy();
    }

    // Android desktop shows the app label as the window title. The
    // packaged EXE carries it in the version resource (FileDescription,
    // written from the manifest label at app-build time); fall back to
    // ProductName, then the file stem.
    static std::wstring VersionString(const wchar_t* path, const wchar_t* name) {
        cw32::DWORD handle = 0;
        const cw32::DWORD size = cw32::Version::Size(path, &handle);
        if (!size) return {};
        std::vector<wchar_t> buffer(size);
        if (!cw32::Version::Load(path, handle, size, buffer.data())) return {};
        struct Trans { WORD language; WORD codepage; };
        Trans* trans = nullptr;
        UINT trans_size = 0;
        if (!cw32::Version::Query(buffer.data(), L"\\VarFileInfo\\Translation",
                            reinterpret_cast<void**>(&trans), &trans_size) ||
            !trans || trans_size < sizeof(Trans))
            return {};
        wchar_t query[128]{};
        swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\%s", trans->language, trans->codepage, name);
        wchar_t* value = nullptr;
        UINT value_size = 0;
        if (!cw32::Version::Query(buffer.data(), query, reinterpret_cast<void**>(&value), &value_size) ||
            !value || !value_size)
            return {};
        return {value, value_size};
    }

    HRESULT InitializeWindow(const wchar_t* executable) {
        cw32::Shell::ExtractIconEx(executable, 0, &icon_, nullptr, 1);
        auto title = VersionString(executable, L"FileDescription");
        if (title.empty()) title = VersionString(executable, L"ProductName");
        if (title.empty()) title = std::filesystem::path(executable).stem().wstring();
        cw32::CreateParams parameters{};
        parameters.title = title.c_str();
        parameters.style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        parameters.x = CW_USEDEFAULT;
        parameters.y = CW_USEDEFAULT;
        parameters.width = 1024;
        parameters.height = 768;
        auto* created = Create(parameters);
        if (!created) {
            const auto error = cw32::System::GetLastError();
            return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
        }
        event_window_.store(Handle(), std::memory_order_release);
        auto* icon = icon_ ? icon_ : cw32::Icon::Load(nullptr, IDI_APPLICATION);
        created->SendMessageW(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
        created->SendMessageW(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        return S_OK;
    }

    HRESULT InitializeGraphics() {
        auto result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device_.put(), nullptr, nullptr);
        if (FAILED(result))
            result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device_.put(), nullptr, nullptr);
        if (FAILED(result))
            return result;
        cw32::com::com_ptr<ID3D11DeviceContext> immediate;
        device_->GetImmediateContext(immediate.put());
        cw32::com::com_ptr<ID3D11Multithread> protection;
        if (SUCCEEDED(immediate.as(protection))) protection->SetMultithreadProtected(TRUE);
        cw32::com::com_ptr<IDXGIDevice> dxgi;
        cw32::com::com_ptr<IDXGIAdapter> adapter;

        if (FAILED(result = device_.as(dxgi)) ||
            FAILED(result = dxgi->GetAdapter(adapter.put())) ||
            FAILED(result = adapter->GetParent(__uuidof(IDXGIFactory2), factory_.put_void())))
            return result;

        cw32::RECT area{};
        Handle()->GetClientRect(&area);
        width_ = static_cast<UINT>(area.right);
        height_ = static_cast<UINT>(area.bottom);
        if (FAILED(result = CreateChain(width_, height_, swap_chain_)) ||
            FAILED(result = DCompositionCreateDevice(dxgi.get(), __uuidof(IDCompositionDevice), composition_.put_void())) ||
            FAILED(result = composition_->CreateTargetForHwnd(reinterpret_cast<HWND>(Handle()), TRUE, target_.put())))
            return result;
        if (FAILED(result = composition_->CreateVisual(visual_.put())))
            return result;
        if (FAILED(result = visual_->SetContent(swap_chain_.get())) ||
            FAILED(result = target_->SetRoot(visual_.get())) ||
            FAILED(result = composition_->Commit()))
            return result;
        visible_chain_ = swap_chain_.get();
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
        StartFramePacer();
        cw32::MSG message{};
        int message_result = 0;
        while (!closed_) {
            const auto status = cw32::Wnd::GetMessage(&message, nullptr, 0, 0);
            if (status <= 0) {
                if (status == 0)
                    cw32::Wnd::PostQuitMessage(static_cast<int>(message.wParam));
                message_result = status < 0 ? static_cast<int>(cw32::System::GetLastError()) : 0;
                break;
            }
            cw32::Wnd::TranslateMessage(&message);
            cw32::Wnd::DispatchMessageW(&message);
        }
        RequestStop();
        StopFramePacer();
        if (worker_.joinable()) worker_.join();
        {
            std::lock_guard lock(work_mutex_);
            if (!worker_error_.empty()) error = worker_error_;
        }
        if (result_) return result_;
        return message_result;
    }

private:
    HRESULT CreateChain(UINT width, UINT height, cw32::com::com_ptr<IDXGISwapChain1>& chain) {
        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = width;
        description.Height = height;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.Scaling = DXGI_SCALING_STRETCH;
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        return factory_->CreateSwapChainForComposition(device_.get(), &description, nullptr, chain.put());
    }

    void AttachSurface() {
        attached_ = true;
        RequestSize(width_, height_);
    }

    void QueueWork(WorkItem item) {
        bool accepted = false;
        // Surface changes and activation also need to interrupt loopOnce.
        const bool wake = runtime_ready_ || item.kind == WorkKind::Input;
        {
            std::lock_guard lock(work_mutex_);
            if (stop_requested_) return;
            const bool resize = item.kind == WorkKind::Surface && item.has_surface;
            accepted = work_queue_.Push(std::move(item), [resize](const WorkItem& candidate) {
                if (resize) return candidate.kind == WorkKind::Surface && candidate.has_surface;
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

    // Dynamic frame pacing: tick sources feed one deduplicated pending
    // frame request (PendingFrameRequest), so any number of sources
    // firing at the same moment collapses to a single frame request:
    //   * one pacer thread per attached monitor, ticking at that
    //     monitor's own refresh period;
    //   * input devices and resizes, via the existing immediate wake
    //     path (QueueWork -> session_.Wake()).
    // Pacers run on their own threads, never the UI thread, so frame
    // generation and guest relayout stay off the window message loop:
    // Win32 input/resize handling never waits on Android frame work.
    // All sources stop while the window is minimized or hidden.
    static std::vector<UINT> MonitorPeriodsMs() {
        std::vector<UINT> periods;
        EnumDisplayMonitors(nullptr, nullptr,
            [](HMONITOR monitor, HDC, LPRECT, LPARAM value) -> BOOL {
                MONITORINFOEXW info{};
                info.cbSize = sizeof(info);
                if (!GetMonitorInfoW(monitor, &info)) return TRUE;
                DEVMODEW mode{};
                mode.dmSize = sizeof(mode);
                if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
                    mode.dmDisplayFrequency > 1) {
                    const UINT period = 1000 / static_cast<UINT>(mode.dmDisplayFrequency);
                    reinterpret_cast<std::vector<UINT>*>(value)->push_back(
                        (std::clamp)(period, 4u, 50u));
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&periods));
        if (periods.empty()) periods.push_back(16);
        return periods;
    }

    void StartFramePacer() {
        cw32::Multimedia::BeginPeriod(1);
        for (const UINT period : MonitorPeriodsMs())
            pacers_.emplace_back([this, period] { FramePacerLoop(period); });
    }

    void StopFramePacer() {
        pacer_stop_.store(true, std::memory_order_release);
        for (auto& pacer : pacers_)
            if (pacer.joinable()) pacer.join();
        pacers_.clear();
        cw32::Multimedia::EndPeriod(1);
    }

    void RefreshFramePacers() {
        // Display topology/refresh changed: rebuild the source set.
        StopFramePacer();
        pacer_stop_.store(false, std::memory_order_release);
        StartFramePacer();
    }

    void FramePacerLoop(UINT period_ms) {
        using namespace std::chrono;
        const auto period = milliseconds(period_ms);
        auto next_tick = steady_clock::now();
        while (!pacer_stop_.load(std::memory_order_acquire)) {
            next_tick += period;
            const auto now = steady_clock::now();
            if (next_tick <= now) next_tick = now + period;
            // Ready engines must receive frame requests while the host is
            // hidden, or a delayed first frame can never reveal the window.
            // RequestFrame checks stop_requested_ under work_mutex_.
            if (runtime_ready_ && !minimized_)
                RequestFrame();
            std::this_thread::sleep_until(next_tick);
        }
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
        if (target && !target->PostMessage(runtime_event_message, event, 0)) {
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
            bool resize_failed = false;
            UINT surface_width = 0, surface_height = 0;
            cw32::com::com_ptr<IDXGISwapChain1> spare;
            for (;;) {
                std::deque<WorkItem> work;
                bool render = false;
                bool surface_changed = false;
                {
                    std::unique_lock lock(work_mutex_);
                    work_ready_.wait(lock, [this] {
                        return stop_requested_ || frame_requested_.pending() || !work_queue_.empty();
                    });
                    if (stop_requested_) break;
                    work = work_queue_.TakeAll();
                    render = frame_requested_.Consume();
                }
                for (auto& item : work) {
                    if (resize_failed) break;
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
                        // Detach only on genuine surface removal. A resize
                        // keeps the engine surface alive: destroying and
                        // recreating it per drag step is the main source
                        // of resize lag/jitter (HWUI EGL recreation per
                        // step, first frame after each resize missed).
                        if (!item.has_surface) {
                            if (has_surface) session_.Surface(nullptr);
                            has_surface = false;
                            surface_width = surface_height = 0;
                            break;
                        }
                        has_surface = true;
                        surface_changed = true;
                        if (surface_width != item.surface.width ||
                            surface_height != item.surface.height) {
                            // Prepare the next size on the spare chain and
                            // publish it only after a complete frame. The
                            // spare is reused across consecutive drag
                            // steps until the UI publishes it.
                            const bool rotate = visible_chain_ == swap_chain_.get();
                            auto& target = rotate ? spare : swap_chain_;
                            const auto status = target
                                ? target->ResizeBuffers(0, item.surface.width, item.surface.height,
                                    DXGI_FORMAT_UNKNOWN, 0)
                                : CreateChain(item.surface.width, item.surface.height, target);
                            if (FAILED(status)) {
                                resize_failed = true;
                                SetWorkerFailure(status, L"Cannot resize the Android composition surface.");
                                break;
                            }
                            if (rotate) swap_chain_.swap(spare);
                            surface_width = item.surface.width;
                            surface_height = item.surface.height;
                        }
                        item.surface.dxgi_swap_chain = swap_chain_.get();
                        session_.Surface(&item.surface);
                        render = true;
                        break;
                    }
                }
                if (resize_failed) break;
                if (!render || (!active && !surface_changed) || !has_surface) continue;

                WinAndFrameV1 frame{};
                const auto status = session_.Frame(frame);
                if (status) {
                    SetWorkerFailure(status, L"The Android frame callback failed (error " +
                        std::to_wstring(static_cast<unsigned long>(status)) + L").");
                    break;
                }
                const bool direct = frame.format == WinAndPixelFormatV1::CompositionBackBuffer;
                if ((!direct && !frame.pixels) || !frame.width || !frame.height) {
                    if (session_.SupportsWake()) RequestFrame();
                    continue;
                }
                const auto bytes = static_cast<std::uint64_t>(frame.row_bytes) * frame.height;
                if (direct ? (frame.pixels || frame.row_bytes || frame.byte_count) :
                    (frame.format != WinAndPixelFormatV1::Bgra8 ||
                     frame.row_bytes < static_cast<std::uint64_t>(frame.width) * 4 ||
                     bytes > 256ULL * 1024 * 1024 || frame.byte_count < bytes)) {
                    SetWorkerFailure(ERROR_INVALID_DATA,
                        L"The Android engine returned an invalid frame buffer.");
                    break;
                }
                // Stale-size frame (drawn before the latest resize landed):
                // presenting it now would show offset/clipped content for
                // one frame. Drop it and pump again; the next frame is
                // drawn at the current size. This is the offset-then-fix
                // artifact class.
                if (frame.width != surface_width || frame.height != surface_height) {
                    if (session_.SupportsWake()) RequestFrame();
                    continue;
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

    template<UINT> friend struct cw32::MsgTraits;

    void OnPaint() {}

    // Start layout while Windows is negotiating the size. Only WM_SIZE
    // determines the actual bounds, including snapping and the final release.
    bool OnSizing(RECT& proposed) {
        cw32::RECT outer{}, client{};
        if (!window_visible_ || minimized_ || !Handle()->GetRect(&outer) ||
            !Handle()->GetClientRect(&client)) return false;
        const int width = client.right + (proposed.right - proposed.left) - (outer.right - outer.left);
        const int height = client.bottom + (proposed.bottom - proposed.top) - (outer.bottom - outer.top);
        if (width > 0 && height > 0) RequestSize(width, height);
        return true;
    }

    void RequestSize(UINT width, UINT height) {
        if (requested_width_ == width && requested_height_ == height) return;
        requested_width_ = width;
        requested_height_ = height;
        resize_pending_ = true;
        const WinAndSurfaceV1 surface{reinterpret_cast<HWND>(Handle()), device_.get(), nullptr, width, height};
        QueueSurface(&surface);
    }

    void OnExitSizeMove() {
        cw32::RECT client{};
        if (attached_ && !minimized_ && Handle()->GetClientRect(&client) &&
            client.right > 0 && client.bottom > 0)
            RequestSize(client.right, client.bottom);
    }

    void OnDestroy() {
        Handle()->KillTimer(1);
        event_window_.store(nullptr, std::memory_order_release);
        RequestStop();
        active_ = false;
        runtime_ready_ = false;
        attached_ = false;
        closed_ = true;
    }

    void OnActivate(UINT state) {
        if (!attached_ || !runtime_ready_) return;
        const bool active = state != WA_INACTIVE;
        if (active == active_) return;
        active_ = active;
        WorkItem item;
        item.kind = WorkKind::Activity;
        item.activity = active ? WinAndActivityV1::Resume : WinAndActivityV1::Pause;
        QueueWork(std::move(item));
    }

    void OnDpiChanged(const RECT& bounds) {
        Handle()->SetPos(nullptr, bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
        RefreshFramePacers();
    }

    void OnSize(UINT type, int width, int height) {
        if (!attached_) return;
        const bool restored = minimized_ && type != SIZE_MINIMIZED;
        minimized_ = type == SIZE_MINIMIZED;
        if (minimized_ || width <= 0 || height <= 0) return;
        width_ = width;
        height_ = height;
        if (restored) requested_width_ = 0;
        RequestSize(width_, height_);
    }

    void OnTimer(UINT_PTR id) {
        if (id == 1 && !minimized_) RequestFrame();
    }

    void OnRuntimeEvent(UINT event) {
        if (event == runtime_ready_event) {
            runtime_ready_ = true;
            return;
        }
        if (event == runtime_failed_event) {
            {
                std::lock_guard lock(work_mutex_);
                result_ = worker_status_ ? worker_status_ : ERROR_GEN_FAILURE;
            }
            if (Handle()) Handle()->Destroy();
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
        // The worker waits for acknowledgement before ResizeBuffers, so the
        // completed frame still owns this buffer even if WM_SIZE raced it.
        const bool can_present = attached_ && !minimized_;
        if (can_present && frame.format == WinAndPixelFormatV1::Bgra8) {
            result_ = UploadFrame(frame);
        }
        // A direct renderer may reuse buffer 0 only after Present rotates it.
        const auto acknowledge = [this] {
            {
                std::lock_guard lock(work_mutex_);
                frame_acknowledged_ = true;
            }
            work_ready_.notify_all();
        };
        if (!result_ && can_present && !activation_queued_) {
            WorkItem resume;
            resume.kind = WorkKind::Activity;
            resume.activity = WinAndActivityV1::Resume;
            QueueWork(std::move(resume));
            activation_queued_ = true;
        }
        if (!result_) {
            if (can_present) {
                const bool current_size = frame.width == width_ && frame.height == height_ &&
                    frame.width == requested_width_ && frame.height == requested_height_;
                HRESULT presented = S_OK;
                if (current_size) {
                    // The guest already drew at the requested size: publish
                    // the resized chain first so this very Present shows
                    // the new size (no one-frame-stale live resize).
                    presented = PublishFrame(frame.format == WinAndPixelFormatV1::CompositionBackBuffer,
                                             frame.height);
                    if (SUCCEEDED(presented))
                        presented = swap_chain_->Present(0, 0);
                } else {
                    presented = swap_chain_->Present(resize_pending_ ? 0 : 1, 0);
                    if (SUCCEEDED(presented))
                        presented = PublishFrame(frame.format == WinAndPixelFormatV1::CompositionBackBuffer,
                                                 frame.height);
                }
                if (FAILED(presented)) result_ = presented;
                if (SUCCEEDED(presented) && resize_pending_ && !current_size) {
                    std::fprintf(stderr, "[WinAnd host] Presented live resize %ux%u at native scale\n",
                        frame.width, frame.height);
                }
                if (SUCCEEDED(presented) && current_size && resize_pending_) {
                    resize_pending_ = false;
                    std::fprintf(stderr, "[WinAnd host] Presented resized Activity %ux%u via %s\n",
                        width_, height_, frame.format == WinAndPixelFormatV1::CompositionBackBuffer
                            ? "DirectComposition" : "software");
                    std::fflush(stderr);
                }
                if (presented == S_OK && !window_visible_) {
                    const auto committed = composition_->Commit();
                    if (FAILED(committed)) {
                        result_ = committed;
                    } else {
                        active_ = true;
                        Handle()->Show(SW_SHOW);
                        // The first ShowWindow can honor a launcher-supplied
                        // startup show state. This host is ready to reveal now.
                        if (!Handle()->IsVisible())
                            Handle()->SetPos(nullptr, 0, 0, 0, 0,
                                SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE);
                        window_visible_ = Handle()->IsVisible() != FALSE;
                        if (window_visible_) {
                            Handle()->SetForeground();
                            Handle()->Update();
                            std::fprintf(stderr, "[WinAnd host] Window shown with first Android frame\n");
                            std::fflush(stderr);
                        } else {
                            result_ = ERROR_INVALID_WINDOW_HANDLE;
                        }
                    }
                }
            }
        }
        acknowledge();
        if (result_ && Handle()) Handle()->Destroy();
    }

    int UploadFrame(const WinAndFrameV1& frame) {
        if (!frame.width || !frame.height || frame.format != WinAndPixelFormatV1::Bgra8 ||
            frame.row_bytes < frame.width * 4ULL ||
            frame.height > UINT_MAX / frame.row_bytes ||
            frame.byte_count < static_cast<std::uint64_t>(frame.row_bytes) * frame.height)
            return ERROR_INVALID_DATA;

        cw32::com::com_ptr<ID3D11Texture2D> back_buffer;
        const auto result = swap_chain_->GetBuffer(0, __uuidof(ID3D11Texture2D), back_buffer.put_void());
        if (FAILED(result)) return result;
        D3D11_TEXTURE2D_DESC description{};
        back_buffer->GetDesc(&description);
        if (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            description.Width != frame.width || description.Height != frame.height)
            return ERROR_INVALID_DATA;
        cw32::com::com_ptr<ID3D11DeviceContext> context;
        device_->GetImmediateContext(context.put());
        if (!context) return ERROR_INVALID_HANDLE;
        context->UpdateSubresource(back_buffer.get(), 0, nullptr, frame.pixels,
                                   frame.row_bytes, 0);
        return 0;
    }

    HRESULT PublishFrame(bool direct_gpu, UINT buffer_height) {
        // The window can grow again while HWUI draws. Flip about the actual
        // buffer edge and let the client clip it, keeping one pixel per pixel.
        if (visible_chain_ == swap_chain_.get() &&
            direct_gpu == visual_flipped_ &&
            (!direct_gpu || transform_height_ == buffer_height)) return S_OK;
        D2D_MATRIX_3X2_F transform{};
        transform.m11 = 1.0f;
        transform.m22 = direct_gpu ? -1.0f : 1.0f;
        transform.dy = direct_gpu ? static_cast<float>(buffer_height) : 0.0f;
        auto result = visual_->SetContent(swap_chain_.get());
        if (SUCCEEDED(result)) result = visual_->SetTransform(transform);
        if (SUCCEEDED(result)) result = composition_->Commit();
        if (SUCCEEDED(result)) {
            visible_chain_ = swap_chain_.get();
            visual_flipped_ = direct_gpu;
            transform_height_ = direct_gpu ? buffer_height : 0;
        }
        return result;
    }

    void SendInput(WinAndInputKindV1 kind, POINT point, int value, UINT flags) {
        if (!attached_ || !runtime_ready_) return;
        WorkItem item;
        item.kind = WorkKind::Input;
        flags &= ~0x1e000000U;
        if (cw32::Input::GetKeyState(VK_SHIFT) < 0) flags |= 1u << 25;
        if (cw32::Input::GetKeyState(VK_MENU) < 0) flags |= 1u << 26;
        if (cw32::Input::GetKeyState(VK_CONTROL) < 0) flags |= 1u << 27;
        if (cw32::Input::GetKeyState(VK_LWIN) < 0 || cw32::Input::GetKeyState(VK_RWIN) < 0) flags |= 1u << 28;
        item.input = {kind, point.x, point.y, value, flags};
        QueueWork(std::move(item));
    }

    void OnWheel(cw32::Wnd* window, cw32::POINT point, short delta, UINT flags, bool horizontal) {
        window->ScreenToClient(&point);
        SendInput(WinAndInputKindV1::Wheel, POINT{point.x, point.y}, delta,
            flags | (horizontal ? 0x10000U : 0));
    }

    void OnMouseMove(UINT flags, int x, int y) {
        if (!mouse_leave_tracking_) {
            TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, reinterpret_cast<HWND>(Handle()), 0};
            mouse_leave_tracking_ = TrackMouseEvent(&tracking) != FALSE;
        }
        last_pointer_ = {x, y};
        SendInput(WinAndInputKindV1::PointerMove, {x, y}, 0, flags);
    }

    void OnMouseLeave() {
        mouse_leave_tracking_ = false;
        SendInput(WinAndInputKindV1::PointerLeave, last_pointer_, 0, 0);
    }

    std::optional<LRESULT> OnPointer(UINT message, UINT id) {
        using Kind = WinAndInputKindV1;
        if (message == WM_POINTERCAPTURECHANGED) {
            SendInput(Kind::TouchCancel, {}, static_cast<int>(id), 0);
            return std::nullopt;
        }
        POINTER_INFO info{};
        if (!GetPointerInfo(id, &info) || info.pointerType != PT_TOUCH) return std::nullopt;
        POINT point = info.ptPixelLocation;
        const bool cancel = (info.pointerFlags & POINTER_FLAG_CANCELED) ||
            !Handle()->ScreenToClient(reinterpret_cast<cw32::POINT*>(&point));
        const auto kind = cancel ? Kind::TouchCancel :
            message == WM_POINTERDOWN ? Kind::TouchDown :
            message == WM_POINTERUP ? Kind::TouchUp : Kind::TouchMove;
        SendInput(kind, point, static_cast<int>(id), 0);
        return 0; // Consume touch to prevent Windows promoting it to a second mouse click.
    }

    void OnLButtonDown(UINT flags, int x, int y) { SendButton(flags, x, y, 1); }
    void OnLButtonUp(UINT flags, int x, int y) { SendButton(flags, x, y, -1); }
    void OnLButtonDblClk(UINT flags, int x, int y) {
        OnLButtonDown(flags, x, y);
    }
    void OnCaptureChanged() {
        if (!pointer_capture_active_) return;
        pointer_capture_active_ = false;
        SendInput(WinAndInputKindV1::PointerButton, last_pointer_, 0, 0);
    }
    void OnRButtonDown(UINT flags, int x, int y) { SendButton(flags, x, y, 2); }
    void OnRButtonUp(UINT flags, int x, int y) { SendButton(flags, x, y, -2); }

    void SendButton(UINT flags, int x, int y, int button) {
        if (button > 0 && !pointer_capture_active_) {
            Handle()->SetCapture();
            pointer_capture_active_ = cw32::Wnd::GetCapture() == Handle();
        }
        last_pointer_ = {x, y};
        SendInput(WinAndInputKindV1::PointerButton, last_pointer_, button, flags);
        if (button < 0 && !(flags & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) {
            pointer_capture_active_ = false;
            if (cw32::Wnd::GetCapture() == Handle()) ::ReleaseCapture();
        }
    }

    void OnMouseWheel(short delta, UINT flags, int x, int y) {
        OnWheel(Handle(), cw32::POINT{x, y}, delta, flags, false);
    }

    void OnMouseHWheel(UINT flags, short delta, POINT point) {
        OnWheel(Handle(), cw32::POINT{point.x, point.y}, delta, flags, true);
    }

    LRESULT OnSystemKey(UINT message, cw32::Wnd*, UINT key, UINT repeat, UINT flags) {
        SendKey(key, repeat, flags);
        return cw32::DefWindowProcW(Handle(), message, key, MAKELPARAM(repeat, flags));
    }

    void OnKeyDown(UINT key, LPARAM data) { SendKey(key, LOWORD(data), HIWORD(data)); }
    void OnKeyUp(UINT key, LPARAM data) { SendKey(key, LOWORD(data), HIWORD(data)); }

    void SendKey(UINT key, UINT repeat, UINT flags) {
        if (key == VK_SHIFT) key = cw32::Input::MapVirtualKey(flags & 0xff, MAPVK_VSC_TO_VK_EX);
        if (key == VK_CONTROL) key = (flags & KF_EXTENDED) ? VK_RCONTROL : VK_LCONTROL;
        if (key == VK_MENU) key = (flags & KF_EXTENDED) ? VK_RMENU : VK_LMENU;
        SendInput(WinAndInputKindV1::Key, {}, static_cast<int>(key), MAKELONG(repeat, flags));
    }

    void OnChar(wchar_t text, LPARAM) {
        SendInput(WinAndInputKindV1::Text, {}, static_cast<int>(text), 0);
    }

    LRESULT OnImeComposition(WPARAM composition, LPARAM flags) {
        if (!(flags & GCS_RESULTSTR))
            return cw32::DefWindowProcW(Handle(), WM_IME_COMPOSITION, composition, flags);
        const auto context = ImmGetContext(reinterpret_cast<HWND>(Handle()));
        if (!context)
            return cw32::DefWindowProcW(Handle(), WM_IME_COMPOSITION, composition, flags);
        struct ImmContext final {
            HWND window;
            HIMC context;
            ~ImmContext() { ImmReleaseContext(window, context); }
        } context_guard{reinterpret_cast<HWND>(Handle()), context};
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
                    // DefWindowProc would promote the same result to WM_IME_CHAR.
                    return 0;
                }
            } catch (...) {
            }
        }
        return cw32::DefWindowProcW(Handle(), WM_IME_COMPOSITION, composition, flags);
    }

    Session& session_;
    std::thread worker_;
    std::thread wake_worker_;
    std::vector<std::thread> pacers_;
    std::atomic<bool> pacer_stop_{false};
    std::atomic<cw32::Wnd*> event_window_{nullptr};
    std::mutex work_mutex_;
    std::condition_variable work_ready_;
    BoundedCoalescingQueue<WorkItem> work_queue_{4096};
    WinAndFrameV1 pending_frame_{};
    UINT requested_width_ = 0, requested_height_ = 0;
    std::wstring worker_error_;
    int worker_status_ = 0;
    bool stop_requested_ = false;
    bool wake_requested_ = false;
    PendingFrameRequest frame_requested_;
    bool frame_available_ = false;
    bool frame_acknowledged_ = false;
    cw32::Icon* icon_ = nullptr;
    bool attached_ = false;
    bool active_ = false;
    std::atomic_bool minimized_{false};
    bool resize_pending_ = false;
    bool visual_flipped_ = false;
    UINT transform_height_ = 0;
    bool closed_ = false;
    std::atomic_bool runtime_ready_{false};
    bool window_visible_ = false;
    bool activation_queued_ = false;
    bool pointer_capture_active_ = false;
    bool mouse_leave_tracking_ = false;
    POINT last_pointer_{};
    UINT width_ = 0;
    UINT height_ = 0;
    int result_ = 0;
    cw32::com::com_ptr<ID3D11Device> device_;
    cw32::com::com_ptr<IDXGIFactory2> factory_;
    // Worker changes the render chain only between acknowledged frames.
    cw32::com::com_ptr<IDXGISwapChain1> swap_chain_;
    IDXGISwapChain1* visible_chain_ = nullptr;
    cw32::com::com_ptr<IDCompositionDevice> composition_;
    cw32::com::com_ptr<IDCompositionTarget> target_;
    cw32::com::com_ptr<IDCompositionVisual> visual_;
};

} // namespace

int Session::RunWindow(const WinAndGuestV1& guest, std::wstring& error) {
    struct ComApartment {
        HRESULT status = static_cast<HRESULT>(cw32::Com::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
        ~ComApartment() {
            if (SUCCEEDED(status)) cw32::Com::CoUninitialize();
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
