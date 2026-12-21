#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(DeviceContext,
		DECLARE_METHOD(INT, SaveDC, SaveDC, 4, ())
		DECLARE_METHOD(BOOL, RestoreDC, RestoreDC, 8, (INT savedState))
		DECLARE_METHOD(BOOL, Delete, DeleteDC, 4, ())
		DECLARE_METHOD(GraphicsObject*, Select, SelectObject, 8, (GraphicsObject* object))
		DECLARE_METHOD(INT, SetMapMode, SetMapMode, 8, (INT mode))
		DECLARE_METHOD(INT, GetCaps, GetDeviceCaps, 8, (INT index))
		DECLARE_METHOD(BOOL, PatBlt, PatBlt, 24, (INT x, INT y, INT width, INT height, DWORD rasterOperation))
		DECLARE_METHOD(BOOL, BitBlt, BitBlt, 36, (INT x, INT y, INT width, INT height, DeviceContext* source, INT sourceX, INT sourceY, DWORD rasterOperation))
		DECLARE_METHOD(BOOL, StretchBlt, StretchBlt, 44, (INT x, INT y, INT width, INT height, DeviceContext* source, INT sourceX, INT sourceY, INT sourceWidth, INT sourceHeight, DWORD rasterOperation))
		DECLARE_METHOD(BOOL, MaskBlt, MaskBlt, 48, (INT x, INT y, INT width, INT height, DeviceContext* source, INT sourceX, INT sourceY, Bitmap* mask, INT maskX, INT maskY, DWORD rasterOperation))
		DECLARE_METHOD(BOOL, TextOutW, TextOutW, 20, (INT x, INT y, const WCHAR* text, INT length))
		DECLARE_METHOD(BOOL, ExtTextOutW, ExtTextOutW, 32, (INT x, INT y, UINT options, const RECT* rect, const WCHAR* text, UINT length, const INT* spacing))
		DECLARE_METHOD(COLORREF, SetTextColor, SetTextColor, 8, (COLORREF color))
		DECLARE_METHOD(COLORREF, SetBkColor, SetBkColor, 8, (COLORREF color))
		DECLARE_METHOD(INT, SetBkMode, SetBkMode, 8, (INT mode))
		DECLARE_METHOD(BOOL, Rectangle, Rectangle, 20, (INT left, INT top, INT right, INT bottom))
		DECLARE_METHOD(BOOL, Ellipse, Ellipse, 20, (INT left, INT top, INT right, INT bottom))
		DECLARE_METHOD(BOOL, MoveToEx, MoveToEx, 16, (INT x, INT y, POINT* previous))
		DECLARE_METHOD(BOOL, LineTo, LineTo, 12, (INT x, INT y))
		DECLARE_METHOD(BOOL, FillRect, FillRect, 12, (const RECT* rect, Brush* brush))
		DECLARE_METHOD(BOOL, FrameRect, FrameRect, 12, (const RECT* rect, Brush* brush))
		DECLARE_METHOD(BOOL, InvertRect, InvertRect, 8, (const RECT* rect))
		DECLARE_METHOD(BOOL, GetCurrentPositionEx, GetCurrentPositionEx, 8, (POINT* point))
		DECLARE_METHOD(BOOL, GetTextExtentPoint32W, GetTextExtentPoint32W, 16, (const WCHAR* text, INT length, SIZE* size))
		DECLARE_METHOD(BOOL, GetTextMetricsW, GetTextMetricsW, 8, (void* metrics))
		DECLARE_METHOD(BOOL, SetViewportOrgEx, SetViewportOrgEx, 16, (INT x, INT y, POINT* previous))
		DECLARE_METHOD(BOOL, SetWindowOrgEx, SetWindowOrgEx, 16, (INT x, INT y, POINT* previous))
		DECLARE_METHOD(BOOL, SetViewportExtEx, SetViewportExtEx, 16, (INT x, INT y, SIZE* previous))
		DECLARE_METHOD(BOOL, SetWindowExtEx, SetWindowExtEx, 16, (INT x, INT y, SIZE* previous))
		DECLARE_METHOD(Bitmap*, CreateBitmap, CreateCompatibleBitmap, 12, (INT width, INT height))
		DECLARE_METHOD(DeviceContext*, CreateCompatible, CreateCompatibleDC, 4, ())
		DECLARE_METHOD(Bitmap*, CreateBitmapFromDIB, CreateDIBitmap, 24, (const void* header, DWORD initialization, const void* bits, const void* info, UINT usage))
		DECLARE_STATIC_METHOD(DeviceContext*, CreateDCW, CreateDCW, 16, (const WCHAR* driver, const WCHAR* device, const WCHAR* output, const void* initData))
		DECLARE_STATIC_METHOD(DeviceContext*, CreateICW, CreateICW, 16, (const WCHAR* driver, const WCHAR* device, const WCHAR* output, const void* initData))
	)

	DECLARE_HANDLE_WRAPPER(GraphicsObject,
		DECLARE_METHOD(BOOL, DeleteObject, DeleteObject, 4, ())
		DECLARE_METHOD(INT, GetObjectW, GetObjectW, 12, (INT bufferSize, void* buffer))
	)
}
