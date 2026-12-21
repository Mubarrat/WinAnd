#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "kernel32.lib")

namespace cw32
{
	class System : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(DWORD, GetLastError, GetLastError, 0, ())
		DECLARE_STATIC_METHOD(VOID, SetLastError, SetLastError, 4, (DWORD error))
		DECLARE_STATIC_METHOD(BOOL, QueryPerformanceCounter, QueryPerformanceCounter, 4, (LARGE_INTEGER* value))
		DECLARE_STATIC_METHOD(BOOL, QueryPerformanceFrequency, QueryPerformanceFrequency, 4, (LARGE_INTEGER* value))
		DECLARE_STATIC_METHOD(DWORD, GetTickCount, GetTickCount, 0, ())
		DECLARE_STATIC_METHOD(ULONGLONG, GetTickCount64, GetTickCount64, 0, ())
		DECLARE_STATIC_METHOD(VOID, GetSystemTime, GetSystemTime, 4, (SYSTEMTIME* time))
		DECLARE_STATIC_METHOD(VOID, GetLocalTime, GetLocalTime, 4, (SYSTEMTIME* time))
		DECLARE_STATIC_METHOD(VOID, GetSystemTimeAsFileTime, GetSystemTimeAsFileTime, 4, (FILETIME* time))
		DECLARE_STATIC_METHOD(BOOL, GetComputerNameW, GetComputerNameW, 8, (WCHAR* buffer, DWORD* size))
		DECLARE_STATIC_METHOD(DWORD, GetVersion, GetVersion, 0, ())
		DECLARE_STATIC_METHOD(BOOL, GetVersionExW, GetVersionExW, 4, (void* versionInformation))
		DECLARE_STATIC_METHOD(VOID, GetSystemInfo, GetSystemInfo, 4, (void* systemInformation))
		DECLARE_STATIC_METHOD(VOID, GetNativeSystemInfo, GetNativeSystemInfo, 4, (void* systemInformation))
		DECLARE_STATIC_METHOD(BOOL, GetLogicalProcessorInformation, GetLogicalProcessorInformation, 8, (void* buffer, DWORD* length))
		DECLARE_STATIC_METHOD(DWORD, GetEnvironmentVariableW, GetEnvironmentVariableW, 12, (const WCHAR* name, WCHAR* buffer, DWORD capacity))
		DECLARE_STATIC_METHOD(BOOL, SetEnvironmentVariableW, SetEnvironmentVariableW, 8, (const WCHAR* name, const WCHAR* value))
		DECLARE_STATIC_METHOD(DWORD, GetCurrentDirectoryW, GetCurrentDirectoryW, 8, (DWORD capacity, WCHAR* buffer))
		DECLARE_STATIC_METHOD(BOOL, SetCurrentDirectoryW, SetCurrentDirectoryW, 4, (const WCHAR* path))
	};

	class ModuleLoader : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(Module*, GetModuleHandleW, GetModuleHandleW, 4, (const WCHAR* moduleName))
		DECLARE_STATIC_METHOD(Module*, LoadLibraryW, LoadLibraryW, 4, (const WCHAR* fileName))
		DECLARE_STATIC_METHOD(Module*, LoadLibraryExW, LoadLibraryExW, 12, (const WCHAR* fileName, KernelObject* file, DWORD flags))
		DECLARE_STATIC_METHOD(BOOL, FreeLibrary, FreeLibrary, 4, (Module* module))
		DECLARE_STATIC_METHOD(FARPROC, GetProcAddress, GetProcAddress, 8, (Module* module, const CHAR* procedureName))
		DECLARE_STATIC_METHOD(BOOL, GetModuleHandleExW, GetModuleHandleExW, 12, (DWORD flags, const WCHAR* moduleName, Module** module))
		DECLARE_STATIC_METHOD(DWORD, GetModuleFileNameW, GetModuleFileNameW, 12, (Module* module, WCHAR* fileName, DWORD capacity))
	};
}
