#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "user32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(Wnd,
		// Lifetime and state: the native HWND is the implicit first argument.
		DECLARE_METHOD(BOOL, DestroyWindow, 4, ())
		DECLARE_METHOD(BOOL, CloseWindow, 4, ())
		DECLARE_METHOD(BOOL, ShowWindow, 8, (INT command))
		DECLARE_METHOD(BOOL, ShowWindowAsync, 8, (INT command))
		DECLARE_METHOD(BOOL, UpdateWindow, 4, ())
		DECLARE_METHOD(BOOL, IsWindow, 4, ())
		DECLARE_METHOD(BOOL, IsWindowVisible, 4, ())
		DECLARE_METHOD(BOOL, IsWindowEnabled, 4, ())
		DECLARE_METHOD(BOOL, IsWindowUnicode, 4, ())
		DECLARE_METHOD(BOOL, IsZoomed, 4, ())
		DECLARE_METHOD(BOOL, IsIconic, 4, ())
		DECLARE_METHOD(BOOL, EnableWindow, 8, (BOOL enable))
		DECLARE_METHOD(BOOL, FlashWindow, 8, (BOOL invert))

		// Geometry and coordinate conversion.
		DECLARE_METHOD(BOOL, GetClientRect, 8, (RECT* rect))
		DECLARE_METHOD(BOOL, GetWindowRect, 8, (RECT* rect))
		DECLARE_METHOD(BOOL, MoveWindow, 24, (INT x, INT y, INT width, INT height, BOOL repaint))
		DECLARE_METHOD(BOOL, SetWindowPos, 28, (Wnd* insertAfter, INT x, INT y, INT width, INT height, UINT flags))
		DECLARE_METHOD(BOOL, ClientToScreen, 8, (POINT* point))
		DECLARE_METHOD(BOOL, ScreenToClient, 8, (POINT* point))
		DECLARE_METHOD(BOOL, BringWindowToTop, 4, ())
		DECLARE_METHOD(BOOL, SetForegroundWindow, 4, ())

		// Text and class information.
		DECLARE_METHOD(BOOL, SetWindowTextW, 8, (const WCHAR* text))
		DECLARE_METHOD(INT, GetWindowTextW, 12, (WCHAR* text, INT capacity))
		DECLARE_METHOD(INT, GetWindowTextLengthW, 4, ())
		DECLARE_METHOD(INT, GetClassNameW, 12, (WCHAR* className, INT capacity))

		// Hierarchy: GetParent is an instance method, never Wnd::GetParent(window).
		DECLARE_METHOD(Wnd*, GetParent, 4, ())
		DECLARE_METHOD(Wnd*, SetParent, 8, (Wnd* parent))
		DECLARE_METHOD(Wnd*, GetWindow, 8, (UINT command))
		DECLARE_METHOD(BOOL, IsChild, 8, (Wnd* child))
		DECLARE_METHOD(INT, GetDlgCtrlID, 4, ())
		DECLARE_METHOD(Wnd*, GetDlgItem, 8, (INT controlId))

		// Painting and device contexts.
		DECLARE_METHOD(DeviceContext*, GetDC, 4, ())
		DECLARE_METHOD(DeviceContext*, GetWindowDC, 4, ())
		DECLARE_METHOD(INT, ReleaseDC, 8, (DeviceContext* dc))
		DECLARE_METHOD(BOOL, InvalidateRect, 12, (const RECT* rect, BOOL erase))
		DECLARE_METHOD(BOOL, ValidateRect, 8, (const RECT* rect))
		DECLARE_METHOD(BOOL, RedrawWindow, 16, (const RECT* rect, Region* updateRegion, UINT flags))
		DECLARE_METHOD(BOOL, GetUpdateRect, 12, (RECT* rect, BOOL erase))

		// Messages and timers.
		DECLARE_METHOD(LRESULT, SendMessageW, 16, (UINT message, WPARAM wParam, LPARAM lParam))
		DECLARE_METHOD(BOOL, PostMessageW, 16, (UINT message, WPARAM wParam, LPARAM lParam))
		DECLARE_METHOD(BOOL, SendNotifyMessageW, 16, (UINT message, WPARAM wParam, LPARAM lParam))
		DECLARE_METHOD(UINT_PTR, SetTimer, 16, (UINT_PTR id, UINT interval, void* callback))
		DECLARE_METHOD(BOOL, KillTimer, 8, (UINT_PTR id))

		// Static operations: the native API does not take an HWND first.
		DECLARE_STATIC_METHOD(Wnd*, GetDesktopWindow, 0, ())
		DECLARE_STATIC_METHOD(Wnd*, GetForegroundWindow, 0, ())
		DECLARE_STATIC_METHOD(Wnd*, GetActiveWindow, 0, ())
		DECLARE_STATIC_METHOD(Wnd*, GetFocus, 0, ())
		DECLARE_STATIC_METHOD(Wnd*, GetCapture, 0, ())
		DECLARE_STATIC_METHOD(Wnd*, FindWindowW, 8, (const WCHAR* className, const WCHAR* windowName))
		DECLARE_METHOD(Wnd*, FindWindowExW, 16, (Wnd* childAfter, const WCHAR* className, const WCHAR* windowName))
		DECLARE_STATIC_METHOD(Wnd*, WindowFromPoint, 8, (POINT point))
		DECLARE_METHOD(Wnd*, ChildWindowFromPoint, 12, (POINT point))
		DECLARE_METHOD(Wnd*, GetTopWindow, 4, ())
	)
}
