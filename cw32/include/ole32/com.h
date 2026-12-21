#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "ole32.lib")

namespace cw32
{
	class Com : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(HRESULT, CoInitializeEx, CoInitializeEx, 8, (void* reserved, DWORD concurrencyModel))
		DECLARE_STATIC_METHOD(VOID, CoUninitialize, CoUninitialize, 0, ())
		DECLARE_STATIC_METHOD(HRESULT, CoCreateInstance, CoCreateInstance, 20, (const GUID& classId, void* outer, DWORD context, const GUID& interfaceId, void** result))
		DECLARE_STATIC_METHOD(HRESULT, CoGetClassObject, CoGetClassObject, 20, (const GUID& classId, DWORD context, void* serverInfo, const GUID& interfaceId, void** result))
		DECLARE_STATIC_METHOD(HRESULT, CoInitializeSecurity, CoInitializeSecurity, 36, (void* securityDescriptor, LONG authenticationServices, void* services, void* reserved1, DWORD authenticationLevel, DWORD impersonationLevel, void* authenticationList, DWORD capabilities, void* reserved3))
		DECLARE_STATIC_METHOD(HRESULT, CoMarshalInterface, CoMarshalInterface, 24, (void* stream, const GUID& interfaceId, void* unknown, DWORD destinationContext, void* destinationContextData, DWORD flags))
		DECLARE_STATIC_METHOD(HRESULT, CoUnmarshalInterface, CoUnmarshalInterface, 12, (void* stream, const GUID& interfaceId, void** result))
		DECLARE_STATIC_METHOD(HRESULT, CoGetApartmentType, CoGetApartmentType, 8, (INT* apartmentType, INT* qualifier))
		DECLARE_STATIC_METHOD(HRESULT, CoIncrementMTAUsage, CoIncrementMTAUsage, 4, (void** cookie))
		DECLARE_STATIC_METHOD(HRESULT, CoDecrementMTAUsage, CoDecrementMTAUsage, 4, (void* cookie))
	};
}
