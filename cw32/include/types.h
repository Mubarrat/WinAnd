#pragma once

#if !defined(_WIN32)
#error cw32 targets Windows.
#endif

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace cw32
{
	using VOID = void;
	using BOOL = std::int32_t;
	using BOOLEAN = std::uint8_t;
	using BYTE = std::uint8_t;
	using CHAR = char;
	using WCHAR = wchar_t;
	using WORD = std::uint16_t;
	using DWORD = std::uint32_t;
	using LONG = std::int32_t;
	using ULONG = std::uint32_t;
	using LONGLONG = std::int64_t;
	using ULONGLONG = std::uint64_t;
	using INT = std::int32_t;
	using UINT = std::uint32_t;
	using SHORT = std::int16_t;
	using USHORT = std::uint16_t;
	using SIZE_T = std::size_t;
	using SSIZE_T = std::intptr_t;
	using LONG_PTR = std::intptr_t;
	using ULONG_PTR = std::uintptr_t;
	using DWORD_PTR = std::uintptr_t;
	using UINT_PTR = std::uintptr_t;
	using INT_PTR = std::intptr_t;
	using LPARAM = LONG_PTR;
	using WPARAM = UINT_PTR;
	using LRESULT = LONG_PTR;
	using HRESULT = std::int32_t;
	using ATOM = WORD;
	using COLORREF = DWORD;
	using ACCESS_MASK = DWORD;
	using LANGID = WORD;
	using LCID = DWORD;
	using WCHAR16 = char16_t;

	class BaseHandle;
	class Wnd;
	class Instance;
	class Module;
	class KernelObject;
	class DeviceContext;
	class Bitmap;
	class Brush;
	class Font;
	class Pen;
	class Region;
	class Icon;
	class Cursor;
	class Menu;
	class Monitor;
	class Hook;
	class Palette;
	class GraphicsObject;
	class RegistryKey;
	class Service;
	class Socket;
	class GlobalMemory;
	class LocalMemory;
	class Desktop;
	class WindowStation;

	using FARPROC = INT_PTR (__stdcall*)();

	struct POINT { LONG x; LONG y; };
	struct SIZE { LONG cx; LONG cy; };
	struct RECT { LONG left; LONG top; LONG right; LONG bottom; };
	struct FILETIME { DWORD low; DWORD high; };
	struct SYSTEMTIME
	{
		WORD year, month, dayOfWeek, day;
		WORD hour, minute, second, milliseconds;
	};
	struct LARGE_INTEGER { LONGLONG quadPart; };
	struct GUID
	{
		DWORD data1;
		WORD data2;
		WORD data3;
		BYTE data4[8];
	};
	struct SECURITY_ATTRIBUTES
	{
		DWORD length;
		void* securityDescriptor;
		BOOL inheritHandle;
	};
	struct OVERLAPPED
	{
		ULONG_PTR internal;
		ULONG_PTR internalHigh;
		union { struct { DWORD offset; DWORD offsetHigh; }; void* pointer; };
		KernelObject* event;
	};

	static_assert(sizeof(BOOL) == 4);
	static_assert(sizeof(DWORD) == 4);
	static_assert(sizeof(LONG) == 4);
	static_assert(sizeof(POINT) == 8);
	static_assert(sizeof(RECT) == 16);
	static_assert(sizeof(GUID) == 16);
	static_assert(sizeof(WCHAR) == 2, "Windows wchar_t must be 16-bit");
}
