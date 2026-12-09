#include "startup_window.h"

#include "window_impl.h"

#include <algorithm>
#include <system_error>
#include <utility>

namespace winand::framework {
namespace detail {

constexpr wchar_t window_class[] = L"WinAnd.StartupWindow.V1";
constexpr UINT_PTR animation_timer = 1;

struct WindowState {
    std::wstring_view title;
    std::wstring_view detail;
    unsigned animation = 0;
};

class LoadingWindow;

} // namespace detail

template<>
struct WndStyleTraits<detail::LoadingWindow> {
    static constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
};

template<>
struct WndExStyleTraits<detail::LoadingWindow> {
    static constexpr DWORD ex_style = WS_EX_APPWINDOW;
};

template<>
struct WndClassTraits<detail::LoadingWindow> {
    static constexpr UINT class_style = CS_HREDRAW | CS_VREDRAW;
    static inline HBRUSH background = nullptr;
    static inline LPCWSTR cursor = IDC_ARROW;
    static inline LPCWSTR icon = nullptr;
    static inline LPCWSTR icon_sm = nullptr;
};

namespace detail {

class LoadingWindow final : public CWndImpl<CWnd> {
public:
    static constexpr const wchar_t* GetWndClassName() noexcept { return window_class; }

    explicit LoadingWindow(WindowState& state) noexcept : state_(state) {}

    void OnPaint(CWnd, HDC dc, const RECT&) {
        RECT bounds{};
        GetClientRect(handle, &bounds);
        const auto background = CreateSolidBrush(RGB(24, 28, 38));
        FillRect(dc, &bounds, background);
        DeleteObject(background);
        SetBkMode(dc, TRANSPARENT);

        DrawLabel(dc, state_.title, RGB(242, 244, 248), -25, FW_SEMIBOLD,
                  {28, 30, bounds.right - 28, 72});
        DrawLabel(dc, state_.detail, RGB(169, 177, 192), -16, FW_NORMAL,
                  {28, 76, bounds.right - 28, 105});

        RECT track{36, bounds.bottom - 37, bounds.right - 36, bounds.bottom - 31};
        const auto track_brush = CreateSolidBrush(RGB(54, 62, 78));
        FillRect(dc, &track, track_brush);
        DeleteObject(track_brush);

        const int width = track.right - track.left;
        const int segment = std::max(36, width / 4);
        const int start = track.left + static_cast<int>(state_.animation % (width + segment)) - segment;
        RECT progress{(std::max)(track.left, static_cast<LONG>(start)), track.top,
                      (std::min)(track.right, static_cast<LONG>(start + segment)), track.bottom};
        const auto progress_brush = CreateSolidBrush(RGB(88, 156, 255));
        FillRect(dc, &progress, progress_brush);
        DeleteObject(progress_brush);
    }

    void OnTimer(CWnd, UINT_PTR id) {
        if (id != animation_timer) return;
        RECT bounds{};
        GetClientRect(handle, &bounds);
        state_.animation = (state_.animation + 7) % static_cast<unsigned>(bounds.right + 120);
        InvalidateRect(handle, nullptr, FALSE);
    }

    void OnClose(CWnd window) {
        DestroyWindow(window.handle);
    }

    void OnDestroy(CWnd window) {
        KillTimer(window.handle, animation_timer);
        closed_ = true;
        PostQuitMessage(0);
    }

    bool closed() const noexcept { return closed_; }

private:
    static void DrawLabel(HDC dc, std::wstring_view text, COLORREF color, int height,
                          int weight, RECT area) {
        const auto font = CreateFontW(height, 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        const auto old_font = SelectObject(dc, font);
        SetTextColor(dc, color);
        DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, old_font);
        DeleteObject(font);
    }

    WindowState& state_;
    bool closed_ = false;
};

} // namespace detail

StartupWindow::~StartupWindow() {
    Stop();
}

bool StartupWindow::Start(std::wstring title, std::wstring detail) {
    std::unique_lock lock(mutex_);
    if (thread_.joinable())
        return created_;
    try {
        title_ = std::move(title);
        detail_ = std::move(detail);
        thread_ = std::thread(&StartupWindow::Run, this);
    } catch (...) {
        return false;
    }
    ready_event_.wait(lock, [this] { return ready_; });
    return created_;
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
    detail::WindowState state{title_, detail_};
    detail::LoadingWindow window(state);
    RECT bounds{0, 0, 480, 180};
    const auto style = WndStyleTraits<detail::LoadingWindow>::style;
    const auto ex_style = WndExStyleTraits<detail::LoadingWindow>::ex_style;
    AdjustWindowRectEx(&bounds, style, FALSE, ex_style);
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    const auto instance = GetModuleHandleW(nullptr);
    const bool created = window.Create(instance, title_.c_str(), x, y, width, height);
    if (created) {
        SetTimer(window.handle, detail::animation_timer, 16, nullptr);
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
}

} // namespace winand::framework
