#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "ole32.lib")

namespace cw32
{
	class Com : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(HRESULT, CoInitializeEx, 8, (void* reserved, DWORD concurrencyModel))
		DECLARE_STATIC_METHOD(VOID, CoUninitialize, 0, ())
		DECLARE_STATIC_METHOD(HRESULT, CoCreateInstance, 20, (const GUID& classId, void* outer, DWORD context, const GUID& interfaceId, void** result))
		DECLARE_STATIC_METHOD(HRESULT, CoGetClassObject, 20, (const GUID& classId, DWORD context, void* serverInfo, const GUID& interfaceId, void** result))
	};
}
