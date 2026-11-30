#include <Windows.h>

#include <string>

namespace {

constexpr wchar_t window_class[] = L"WinAnd.DevTools";
constexpr wchar_t window_title[] = L"WinAnd Developer Tools";

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM word, LPARAM data) {
    if (message == WM_CREATE) {
        const auto status = L"Host PID " + std::to_wstring(GetCurrentProcessId());
        const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window, GWLP_HINSTANCE));
        const auto label = CreateWindowExW(0, L"STATIC", status.c_str(), WS_CHILD | WS_VISIBLE,
            24, 24, 360, 24, window, nullptr, instance, nullptr);
        if (!label) return -1;
        SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, word, data);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t*, int show) {
    WNDCLASSW type{};
    type.lpfnWndProc = WindowProcedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    type.lpszClassName = window_class;
    if (!RegisterClassW(&type)) return 1;

    const auto window = CreateWindowExW(0, window_class, window_title, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 760, 480, nullptr, nullptr, instance, nullptr);
    if (!window) return 1;
    ShowWindow(window, show);

    MSG message{};
    BOOL status;
    while ((status = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return status < 0 ? 1 : static_cast<int>(message.wParam);
}
