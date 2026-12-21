#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "shell32.lib")

namespace cw32
{
	class Shell : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(HRESULT, SHGetKnownFolderPath, 16, (const GUID& folderId, DWORD flags, KernelObject* token, WCHAR** path))
		DECLARE_STATIC_METHOD(BOOL, ShellExecuteExW, 4, (void* executeInfo))
	};
}
