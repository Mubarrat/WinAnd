#pragma once
#include "device_context.h"
#include "../import.h"
#pragma comment(lib, "gdi32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(Bitmap,
		DECLARE_STATIC_METHOD(Bitmap*, Create, CreateBitmap, 20, (INT width, INT height, UINT planes, UINT bitsPerPixel, const void* bits))
	)

	DECLARE_HANDLE_WRAPPER(Brush,
		DECLARE_STATIC_METHOD(Brush*, CreateSolid, CreateSolidBrush, 4, (COLORREF color))
		DECLARE_STATIC_METHOD(Brush*, CreateHatch, CreateHatchBrush, 8, (INT hatch, COLORREF color))
		DECLARE_STATIC_METHOD(Brush*, CreatePattern, CreatePatternBrush, 4, (Bitmap* bitmap))
		DECLARE_STATIC_METHOD(Brush*, CreateDIBPattern, CreateDIBPatternBrushPt, 8, (const void* data, UINT usage))
	)

	DECLARE_HANDLE_WRAPPER(Font,
		DECLARE_STATIC_METHOD(Font*, Create, CreateFontW, 56, (INT height, INT width, INT escapement, INT orientation, INT weight, DWORD italic, DWORD underline, DWORD strikeOut, DWORD charSet, DWORD outputPrecision, DWORD clipPrecision, DWORD quality, DWORD pitchAndFamily, const WCHAR* faceName))
		DECLARE_STATIC_METHOD(Font*, CreateIndirect, CreateFontIndirectW, 4, (const void* logicalFont))
	)

	DECLARE_HANDLE_WRAPPER(Pen,
		DECLARE_STATIC_METHOD(Pen*, Create, CreatePen, 12, (INT style, INT width, COLORREF color))
		DECLARE_STATIC_METHOD(Pen*, CreateExtended, ExtCreatePen, 20, (DWORD style, DWORD width, const void* brush, DWORD styleCount, const DWORD* styleEntries))
	)

	DECLARE_HANDLE_WRAPPER(Region,
		DECLARE_STATIC_METHOD(Region*, CreateRect, CreateRectRgn, 16, (INT left, INT top, INT right, INT bottom))
		DECLARE_STATIC_METHOD(Region*, CreateElliptic, CreateEllipticRgn, 16, (INT left, INT top, INT right, INT bottom))
		DECLARE_METHOD(INT, Combine, CombineRgn, 20, (Region* source1, Region* source2, INT mode))
		DECLARE_METHOD(BOOL, Equals, EqualRgn, 8, (Region* second))
	)

	DECLARE_HANDLE_WRAPPER(Palette,
		DECLARE_STATIC_METHOD(Palette*, Create, CreatePalette, 4, (const void* logicalPalette))
	)
}
