#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "kernel32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(Process,
		DECLARE_METHOD(BOOL, GetExitCode, GetExitCodeProcess, 8, (DWORD* exitCode))
		DECLARE_METHOD(BOOL, Terminate, TerminateProcess, 8, (UINT exitCode))
		DECLARE_METHOD(BOOL, GetTimes, GetProcessTimes, 20, (FILETIME* creation, FILETIME* exit, FILETIME* kernel, FILETIME* user))
		DECLARE_METHOD(DWORD, GetId, GetProcessId, 4, ())
		DECLARE_METHOD(BOOL, SetPriority, SetPriorityClass, 8, (DWORD priorityClass))
		DECLARE_METHOD(DWORD, GetPriority, GetPriorityClass, 4, ())
		DECLARE_METHOD(BOOL, GetIoCounters, GetProcessIoCounters, 8, (void* counters))
		DECLARE_METHOD(BOOL, GetAffinityMask, GetProcessAffinityMask, 12, (ULONG_PTR* processMask, ULONG_PTR* systemMask))
		DECLARE_STATIC_METHOD(Process*, Current, GetCurrentProcess, 0, ())
		DECLARE_STATIC_METHOD(DWORD, CurrentId, GetCurrentProcessId, 0, ())
		DECLARE_STATIC_METHOD(Process*, Open, OpenProcess, 12, (DWORD desiredAccess, BOOL inheritHandle, DWORD processId))
		DECLARE_STATIC_METHOD(BOOL, Create, CreateProcessW, 40, (const WCHAR* applicationName, WCHAR* commandLine, SECURITY_ATTRIBUTES* processAttributes, SECURITY_ATTRIBUTES* threadAttributes, BOOL inheritHandles, DWORD creationFlags, void* environment, const WCHAR* currentDirectory, void* startupInfo, void* processInformation))
		DECLARE_STATIC_METHOD(VOID, ExitProcess, ExitProcess, 4, (UINT exitCode))
		DECLARE_STATIC_METHOD(WCHAR*, GetCommandLineW, GetCommandLineW, 0, ())
	)

	DECLARE_HANDLE_WRAPPER(Thread,
		DECLARE_METHOD(DWORD, SuspendThread, SuspendThread, 4, ())
		DECLARE_METHOD(DWORD, ResumeThread, ResumeThread, 4, ())
		DECLARE_METHOD(BOOL, GetExitCode, GetExitCodeThread, 8, (DWORD* exitCode))
		DECLARE_METHOD(BOOL, GetTimes, GetThreadTimes, 20, (FILETIME* creation, FILETIME* exit, FILETIME* kernel, FILETIME* user))
		DECLARE_METHOD(BOOL, SetPriority, SetThreadPriority, 8, (INT priority))
		DECLARE_METHOD(INT, GetPriority, GetThreadPriority, 4, ())
		DECLARE_METHOD(DWORD, GetId, GetThreadId, 4, ())
		DECLARE_STATIC_METHOD(Thread*, Current, GetCurrentThread, 0, ())
		DECLARE_STATIC_METHOD(DWORD, CurrentId, GetCurrentThreadId, 0, ())
		DECLARE_STATIC_METHOD(Thread*, Open, OpenThread, 12, (DWORD desiredAccess, BOOL inheritHandle, DWORD threadId))
		DECLARE_STATIC_METHOD(Thread*, Create, CreateThread, 24, (SECURITY_ATTRIBUTES* attributes, SIZE_T stackSize, void* startAddress, void* parameter, DWORD creationFlags, DWORD* threadId))
		DECLARE_STATIC_METHOD(VOID, Sleep, Sleep, 4, (DWORD milliseconds))
		DECLARE_STATIC_METHOD(BOOL, SwitchToThread, SwitchToThread, 0, ())
	)

	DECLARE_HANDLE_WRAPPER(KernelObject,
		DECLARE_METHOD(BOOL, Close, CloseHandle, 4, ())
		DECLARE_METHOD(void*, HeapAlloc, HeapAlloc, 12, (DWORD flags, SIZE_T bytes))
		DECLARE_METHOD(void*, HeapReAlloc, HeapReAlloc, 16, (DWORD flags, void* memory, SIZE_T bytes))
		DECLARE_METHOD(BOOL, HeapFree, HeapFree, 12, (DWORD flags, void* memory))
		DECLARE_METHOD(SIZE_T, HeapSize, HeapSize, 12, (DWORD flags, const void* memory))
		DECLARE_METHOD(BOOL, HeapValidate, HeapValidate, 12, (DWORD flags, const void* memory))
		DECLARE_STATIC_METHOD(KernelObject*, GetProcessHeap, GetProcessHeap, 0, ())
		DECLARE_METHOD(DWORD, Wait, WaitForSingleObject, 8, (DWORD milliseconds))
		DECLARE_METHOD(DWORD, WaitEx, WaitForSingleObjectEx, 12, (DWORD milliseconds, BOOL alertable))
		DECLARE_STATIC_METHOD(DWORD, WaitForMultipleObjects, WaitForMultipleObjects, 16, (DWORD count, KernelObject* const* handles, BOOL waitAll, DWORD milliseconds))
		DECLARE_STATIC_METHOD(DWORD, WaitForMultipleObjectsEx, WaitForMultipleObjectsEx, 20, (DWORD count, KernelObject* const* handles, BOOL waitAll, DWORD milliseconds, BOOL alertable))
		DECLARE_STATIC_METHOD(BOOL, DuplicateHandle, DuplicateHandle, 28, (Process* sourceProcess, KernelObject* source, Process* targetProcess, KernelObject** target, DWORD desiredAccess, BOOL inheritHandle, DWORD options))
	)

	DECLARE_HANDLE_WRAPPER(File,
		DECLARE_METHOD(BOOL, ReadFile, ReadFile, 20, (void* buffer, DWORD bytesToRead, DWORD* bytesRead, OVERLAPPED* overlapped))
		DECLARE_METHOD(BOOL, WriteFile, WriteFile, 20, (const void* buffer, DWORD bytesToWrite, DWORD* bytesWritten, OVERLAPPED* overlapped))
		DECLARE_METHOD(DWORD, GetSize, GetFileSize, 8, (DWORD* high))
		DECLARE_METHOD(BOOL, GetSize, GetFileSizeEx, 8, (LARGE_INTEGER* size))
		DECLARE_METHOD(BOOL, FlushFileBuffers, FlushFileBuffers, 4, ())
		DECLARE_METHOD(BOOL, SetEndOfFile, SetEndOfFile, 4, ())
		DECLARE_METHOD(BOOL, GetFileInformationByHandle, GetFileInformationByHandle, 8, (void* information))
		DECLARE_METHOD(BOOL, GetTime, GetFileTime, 16, (FILETIME* creation, FILETIME* access, FILETIME* write))
		DECLARE_METHOD(BOOL, SetTime, SetFileTime, 16, (const FILETIME* creation, const FILETIME* access, const FILETIME* write))
		DECLARE_METHOD(BOOL, LockFile, LockFile, 20, (DWORD offsetLow, DWORD offsetHigh, DWORD lengthLow, DWORD lengthHigh))
		DECLARE_METHOD(BOOL, UnlockFile, UnlockFile, 20, (DWORD offsetLow, DWORD offsetHigh, DWORD lengthLow, DWORD lengthHigh))
		DECLARE_METHOD(BOOL, GetOverlappedResult, GetOverlappedResult, 16, (OVERLAPPED* overlapped, DWORD* transferred, BOOL wait))
		DECLARE_STATIC_METHOD(File*, Create, CreateFileW, 28, (const WCHAR* name, DWORD desiredAccess, DWORD shareMode, SECURITY_ATTRIBUTES* attributes, DWORD creationDisposition, DWORD flagsAndAttributes, KernelObject* templateFile))
		DECLARE_STATIC_METHOD(BOOL, Delete, DeleteFileW, 4, (const WCHAR* name))
		DECLARE_STATIC_METHOD(BOOL, Copy, CopyFileW, 12, (const WCHAR* existingName, const WCHAR* newName, BOOL failIfExists))
		DECLARE_STATIC_METHOD(BOOL, Move, MoveFileExW, 12, (const WCHAR* existingName, const WCHAR* newName, DWORD flags))
		DECLARE_STATIC_METHOD(BOOL, CreateDirectory, CreateDirectoryW, 8, (const WCHAR* path, SECURITY_ATTRIBUTES* attributes))
		DECLARE_STATIC_METHOD(BOOL, RemoveDirectory, RemoveDirectoryW, 4, (const WCHAR* path))
		DECLARE_STATIC_METHOD(DWORD, GetTempPath, GetTempPathW, 8, (DWORD capacity, WCHAR* buffer))
		DECLARE_STATIC_METHOD(UINT, CreateTemp, GetTempFileNameW, 16, (const WCHAR* path, const WCHAR* prefix, UINT unique, WCHAR* buffer))
	)

	DECLARE_HANDLE_WRAPPER(Memory,
		DECLARE_STATIC_METHOD(void*, VirtualAlloc, VirtualAlloc, 16, (void* address, SIZE_T size, DWORD allocationType, DWORD protection))
		DECLARE_STATIC_METHOD(BOOL, VirtualFree, VirtualFree, 12, (void* address, SIZE_T size, DWORD freeType))
		DECLARE_STATIC_METHOD(BOOL, VirtualProtect, VirtualProtect, 16, (void* address, SIZE_T size, DWORD newProtection, DWORD* oldProtection))
		DECLARE_STATIC_METHOD(SIZE_T, VirtualQuery, VirtualQuery, 12, (const void* address, void* information, SIZE_T informationLength))
		DECLARE_STATIC_METHOD(BOOL, VirtualLock, VirtualLock, 8, (void* address, SIZE_T size))
		DECLARE_STATIC_METHOD(BOOL, VirtualUnlock, VirtualUnlock, 8, (void* address, SIZE_T size))
		DECLARE_STATIC_METHOD(LocalMemory*, LocalAlloc, LocalAlloc, 8, (UINT flags, SIZE_T bytes))
		DECLARE_STATIC_METHOD(GlobalMemory*, GlobalAlloc, GlobalAlloc, 8, (UINT flags, SIZE_T bytes))
	)

	DECLARE_HANDLE_WRAPPER(LocalMemory,
		DECLARE_METHOD(LocalMemory*, LocalFree, LocalFree, 4, ())
		DECLARE_METHOD(LocalMemory*, LocalReAlloc, LocalReAlloc, 12, (SIZE_T bytes, UINT flags))
	)

	DECLARE_HANDLE_WRAPPER(GlobalMemory,
		DECLARE_METHOD(GlobalMemory*, GlobalFree, GlobalFree, 4, ())
		DECLARE_METHOD(GlobalMemory*, GlobalReAlloc, GlobalReAlloc, 12, (SIZE_T bytes, UINT flags))
	)

	DECLARE_HANDLE_WRAPPER(Event,
		DECLARE_METHOD(BOOL, SetEvent, SetEvent, 4, ())
		DECLARE_METHOD(BOOL, ResetEvent, ResetEvent, 4, ())
		DECLARE_STATIC_METHOD(Event*, Create, CreateEventW, 16, (SECURITY_ATTRIBUTES* attributes, BOOL manualReset, BOOL initialState, const WCHAR* name))
		DECLARE_STATIC_METHOD(Event*, Open, OpenEventW, 12, (DWORD desiredAccess, BOOL inheritHandle, const WCHAR* name))
	)

	DECLARE_HANDLE_WRAPPER(Mutex,
		DECLARE_METHOD(BOOL, ReleaseMutex, ReleaseMutex, 4, ())
		DECLARE_STATIC_METHOD(Mutex*, Create, CreateMutexW, 12, (SECURITY_ATTRIBUTES* attributes, BOOL initialOwner, const WCHAR* name))
		DECLARE_STATIC_METHOD(Mutex*, Open, OpenMutexW, 12, (DWORD desiredAccess, BOOL inheritHandle, const WCHAR* name))
	)

	DECLARE_HANDLE_WRAPPER(Semaphore,
		DECLARE_METHOD(BOOL, Release, ReleaseSemaphore, 8, (LONG releaseCount, LONG* previousCount))
		DECLARE_STATIC_METHOD(Semaphore*, Create, CreateSemaphoreW, 16, (SECURITY_ATTRIBUTES* attributes, LONG initialCount, LONG maximumCount, const WCHAR* name))
		DECLARE_STATIC_METHOD(Semaphore*, Open, OpenSemaphoreW, 12, (DWORD desiredAccess, BOOL inheritHandle, const WCHAR* name))
	)
}
