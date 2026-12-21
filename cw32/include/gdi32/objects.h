#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "gdi32.lib")

namespace cw32
{
	class Bitmap : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Bitmap*, CreateBitmap, 20, (INT width, INT height, UINT planes, UINT bitsPerPixel, const void* bits))
		DECLARE_STATIC_METHOD(Bitmap*, CreateCompatibleBitmap, 12, (DeviceContext* dc, INT width, INT height))
	};

	class Brush : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Brush*, CreateSolidBrush, 4, (COLORREF color))
	};

	class Font : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(INT, EnumFontsW, 16, (DeviceContext* dc, const WCHAR* faceName, void* callback, LPARAM parameter))
	};

	class Pen : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Pen*, CreatePen, 12, (INT style, INT width, COLORREF color))
	};
}
