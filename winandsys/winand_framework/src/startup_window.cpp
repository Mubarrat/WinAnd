#include "startup_window.h"

#include "window_impl.h"

#include <shellapi.h>
#include <system_error>
#include <utility>

namespace winand::framework {
namespace detail {

constexpr wchar_t window_class[] = L"WinAnd.StartupWindow.V1";

struct WindowState {
    HICON large_icon = nullptr;
    HICON small_icon = nullptr;
};

class LoadingWindow;

} // namespace detail

template<>
struct WndStyleTraits<detail::LoadingWindow> {
    static constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
};

namespace detail {

class LoadingWindow final : public CWndImpl<CWnd> {
public:
    static constexpr const wchar_t* GetWndClassName() noexcept { return window_class; }

    explicit LoadingWindow(WindowState& state) noexcept : state_(state) {}

    void OnPaint(CWnd, HDC dc, const RECT&) {
        RECT bounds{};
        GetClientRect(handle, &bounds);
        const auto background = CreateSolidBrush(RGB(250, 250, 250));
        FillRect(dc, &bounds, background);
        DeleteObject(background);
        const int icon_size = 256;
        const int x = (bounds.right - icon_size) / 2;
        const int y = (bounds.bottom - icon_size) / 2;
        if (state_.large_icon)
            DrawIconEx(dc, x, y, state_.large_icon, icon_size, icon_size, 0, nullptr, DI_NORMAL);
    }

    void OnClose(CWnd window) {
        DestroyWindow(window.handle);
    }

    void OnDestroy(CWnd) {
        closed_ = true;
        PostQuitMessage(0);
    }

    bool closed() const noexcept { return closed_; }

private:
    WindowState& state_;
    bool closed_ = false;
};

} // namespace detail

StartupWindow::~StartupWindow() {
    Stop();
}

bool StartupWindow::Start(std::wstring title, std::wstring icon_source) {
    std::unique_lock lock(mutex_);
    if (thread_.joinable())
        return created_;
    try {
        title_ = std::move(title);
        icon_source_ = std::move(icon_source);
        thread_ = std::thread(&StartupWindow::Run, this);
    } catch (...) {
        return false;
    }
    ready_event_.wait(lock, [this] { return ready_; });
    return created_;
}

RECT StartupWindow::Bounds() const noexcept {
    std::lock_guard lock(mutex_);
    RECT bounds{};
    if (window_)
        GetWindowRect(window_, &bounds);
    return bounds;
}

void StartupWindow::Stop() noexcept {
    DWORD thread_id = 0;
    HWND window = nullptr;
    {
        std::lock_guard lock(mutex_);
        thread_id = thread_id_;
        window = window_;
    }
    if (window)
        PostMessageW(window, WM_CLOSE, 0, 0);
    else if (thread_id)
        PostThreadMessageW(thread_id, WM_QUIT, 0, 0);
    if (thread_.joinable())
        thread_.join();
    std::lock_guard lock(mutex_);
    window_ = nullptr;
    thread_id_ = 0;
    ready_ = false;
    created_ = false;
}

void StartupWindow::Run() noexcept {
    const auto thread_id = GetCurrentThreadId();
    detail::WindowState state{};
    UINT icon_resource = 0;
    PrivateExtractIconsW(icon_source_.c_str(), 0, 256, 256,
                         &state.large_icon, &icon_resource, 1, LR_DEFAULTCOLOR);
    if (!state.large_icon)
        ExtractIconExW(icon_source_.c_str(), 0, &state.large_icon, &state.small_icon, 1);
    else
        ExtractIconExW(icon_source_.c_str(), 0, nullptr, &state.small_icon, 1);
    if (!state.large_icon)
        state.large_icon = LoadIconW(nullptr, IDI_APPLICATION);
    if (!state.small_icon)
        state.small_icon = LoadIconW(nullptr, IDI_APPLICATION);
    detail::LoadingWindow window(state);
    const auto instance = GetModuleHandleW(nullptr);
    const bool created = window.Create(instance, title_.c_str(), 1024, 768);
    if (created) {
        window.Window().SendMessage(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(state.large_icon));
        window.Window().SendMessage(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(state.small_icon));
        window.Window().Show(SW_SHOWNORMAL);
        UpdateWindow(window.handle);
    }

    {
        std::lock_guard lock(mutex_);
        thread_id_ = thread_id;
        window_ = created ? window.handle : nullptr;
        created_ = created;
        ready_ = true;
    }
    ready_event_.notify_one();

    if (created) {
        MSG message{};
        while (!window.closed()) {
            const auto result = GetMessageW(&message, nullptr, 0, 0);
            if (result <= 0) break;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    {
        std::lock_guard lock(mutex_);
        window_ = nullptr;
        thread_id_ = 0;
    }
    if (state.large_icon && state.large_icon != LoadIconW(nullptr, IDI_APPLICATION))
        DestroyIcon(state.large_icon);
    if (state.small_icon && state.small_icon != LoadIconW(nullptr, IDI_APPLICATION))
        DestroyIcon(state.small_icon);
}

} // namespace winand::framework
