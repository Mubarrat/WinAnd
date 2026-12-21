#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "advapi32.lib")

namespace cw32
{
	class Identity : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(BOOL, GetUserNameW, 8, (WCHAR* buffer, DWORD* size))
	};

	class Registry : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(LONG, RegCloseKey, 4, (RegistryKey* key))
		DECLARE_STATIC_METHOD(LONG, RegOpenKeyExW, 20, (RegistryKey* key, const WCHAR* subKey, DWORD options, ACCESS_MASK desiredAccess, RegistryKey** result))
		DECLARE_STATIC_METHOD(LONG, RegCreateKeyExW, 36, (RegistryKey* key, const WCHAR* subKey, DWORD reserved, WCHAR* className, DWORD options, ACCESS_MASK desiredAccess, SECURITY_ATTRIBUTES* security, RegistryKey** result, DWORD* disposition))
		DECLARE_STATIC_METHOD(LONG, RegQueryValueExW, 24, (RegistryKey* key, const WCHAR* valueName, DWORD* reserved, DWORD* type, BYTE* data, DWORD* dataSize))
		DECLARE_STATIC_METHOD(LONG, RegSetValueExW, 24, (RegistryKey* key, const WCHAR* valueName, DWORD reserved, DWORD type, const BYTE* data, DWORD dataSize))
		DECLARE_STATIC_METHOD(LONG, RegDeleteValueW, 8, (RegistryKey* key, const WCHAR* valueName))
	};
}
