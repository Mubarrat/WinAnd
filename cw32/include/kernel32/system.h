#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "kernel32.lib")

namespace cw32
{
	class System : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(DWORD, GetLastError, 0, ())
		DECLARE_STATIC_METHOD(VOID, SetLastError, 4, (DWORD error))
		DECLARE_STATIC_METHOD(BOOL, QueryPerformanceCounter, 4, (LARGE_INTEGER* value))
		DECLARE_STATIC_METHOD(BOOL, QueryPerformanceFrequency, 4, (LARGE_INTEGER* value))
		DECLARE_STATIC_METHOD(DWORD, GetTickCount, 0, ())
		DECLARE_STATIC_METHOD(ULONGLONG, GetTickCount64, 0, ())
		DECLARE_STATIC_METHOD(VOID, GetSystemTime, 4, (SYSTEMTIME* time))
		DECLARE_STATIC_METHOD(VOID, GetLocalTime, 4, (SYSTEMTIME* time))
		DECLARE_STATIC_METHOD(BOOL, GetComputerNameW, 8, (WCHAR* buffer, DWORD* size))
	};

	class ModuleLoader : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Module*, GetModuleHandleW, 4, (const WCHAR* moduleName))
		DECLARE_STATIC_METHOD(Module*, LoadLibraryW, 4, (const WCHAR* fileName))
		DECLARE_STATIC_METHOD(BOOL, FreeLibrary, 4, (Module* module))
		DECLARE_STATIC_METHOD(FARPROC, GetProcAddress, 8, (Module* module, const CHAR* procedureName))
	};
}
