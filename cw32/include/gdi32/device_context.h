#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "gdi32.lib")

namespace cw32
{
	class DeviceContext : public BaseHandle
	{
	public:
		DECLARE_METHOD(INT, SaveDC, 4, ())
		DECLARE_METHOD(BOOL, RestoreDC, 8, (INT savedState))
		DECLARE_METHOD(BOOL, DeleteDC, 4, ())
		DECLARE_METHOD(GraphicsObject*, SelectObject, 8, (GraphicsObject* object))
		DECLARE_METHOD(INT, SetMapMode, 8, (INT mode))
		DECLARE_METHOD(INT, GetDeviceCaps, 8, (INT index))
		DECLARE_METHOD(BOOL, PatBlt, 24, (INT x, INT y, INT width, INT height, DWORD rasterOperation))
		DECLARE_METHOD(BOOL, BitBlt, 36, (INT x, INT y, INT width, INT height, DeviceContext* source, INT sourceX, INT sourceY, DWORD rasterOperation))
	};

	class GraphicsObject : public BaseHandle
	{
	public:
		DECLARE_METHOD(BOOL, DeleteObject, 4, ())
	};

	class Bitmap : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Bitmap*, CreateCompatibleBitmap, 12, (DeviceContext* dc, INT width, INT height))
	};
}
