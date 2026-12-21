#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "kernel32.lib")

namespace cw32
{
	class Process : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(KernelObject*, GetCurrentProcess, 0, ())
		DECLARE_STATIC_METHOD(DWORD, GetCurrentProcessId, 0, ())
		DECLARE_STATIC_METHOD(BOOL, GetExitCodeProcess, 8, (KernelObject* process, DWORD* exitCode))
		DECLARE_STATIC_METHOD(BOOL, TerminateProcess, 8, (KernelObject* process, UINT exitCode))
		DECLARE_STATIC_METHOD(BOOL, GetProcessTimes, 20, (KernelObject* process, FILETIME* creation, FILETIME* exit, FILETIME* kernel, FILETIME* user))
	};

	class Thread : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(KernelObject*, GetCurrentThread, 0, ())
		DECLARE_STATIC_METHOD(DWORD, GetCurrentThreadId, 0, ())
		DECLARE_STATIC_METHOD(DWORD, SuspendThread, 4, (KernelObject* thread))
		DECLARE_STATIC_METHOD(DWORD, ResumeThread, 4, (KernelObject* thread))
		DECLARE_STATIC_METHOD(BOOL, GetExitCodeThread, 8, (KernelObject* thread, DWORD* exitCode))
		DECLARE_STATIC_METHOD(VOID, Sleep, 4, (DWORD milliseconds))
		DECLARE_STATIC_METHOD(BOOL, SwitchToThread, 0, ())
	};

	class File : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(BOOL, CloseHandle, 4, (KernelObject* handle))
		DECLARE_STATIC_METHOD(BOOL, ReadFile, 20, (KernelObject* file, void* buffer, DWORD bytesToRead, DWORD* bytesRead, OVERLAPPED* overlapped))
		DECLARE_STATIC_METHOD(BOOL, WriteFile, 20, (KernelObject* file, const void* buffer, DWORD bytesToWrite, DWORD* bytesWritten, OVERLAPPED* overlapped))
		DECLARE_STATIC_METHOD(DWORD, GetFileSize, 8, (KernelObject* file, DWORD* high))
		DECLARE_STATIC_METHOD(BOOL, FlushFileBuffers, 4, (KernelObject* file))
	};

	class Memory : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(void*, VirtualAlloc, 16, (void* address, SIZE_T size, DWORD allocationType, DWORD protection))
		DECLARE_STATIC_METHOD(BOOL, VirtualFree, 12, (void* address, SIZE_T size, DWORD freeType))
		DECLARE_STATIC_METHOD(BOOL, VirtualProtect, 16, (void* address, SIZE_T size, DWORD newProtection, DWORD* oldProtection))
		DECLARE_STATIC_METHOD(SIZE_T, VirtualQuery, 12, (const void* address, void* information, SIZE_T informationLength))
	};

	class Synchronization : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(DWORD, WaitForSingleObject, 8, (KernelObject* handle, DWORD milliseconds))
		DECLARE_STATIC_METHOD(DWORD, WaitForMultipleObjects, 16, (DWORD count, KernelObject* const* handles, BOOL waitAll, DWORD milliseconds))
		DECLARE_STATIC_METHOD(BOOL, SetEvent, 4, (KernelObject* eventHandle))
		DECLARE_STATIC_METHOD(BOOL, ResetEvent, 4, (KernelObject* eventHandle))
		DECLARE_STATIC_METHOD(BOOL, CloseHandle, 4, (KernelObject* handle))
	};
}
