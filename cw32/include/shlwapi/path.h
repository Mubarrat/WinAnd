#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "shlwapi.lib")

namespace cw32
{
	class Path : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(BOOL, PathFileExistsW, PathFileExistsW, 4, (const WCHAR* path))
		DECLARE_STATIC_METHOD(BOOL, PathIsDirectoryW, PathIsDirectoryW, 4, (const WCHAR* path))
		DECLARE_STATIC_METHOD(BOOL, PathCanonicalizeW, PathCanonicalizeW, 8, (WCHAR* destination, const WCHAR* source))
		DECLARE_STATIC_METHOD(WCHAR*, PathCombineW, PathCombineW, 12, (WCHAR* destination, const WCHAR* directory, const WCHAR* file))
		DECLARE_STATIC_METHOD(BOOL, PathIsRelativeW, PathIsRelativeW, 4, (const WCHAR* path))
		DECLARE_STATIC_METHOD(BOOL, PathRemoveFileSpecW, PathRemoveFileSpecW, 4, (WCHAR* path))
	};
}
