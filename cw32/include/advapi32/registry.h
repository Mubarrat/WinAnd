#pragma once
#include "../handles.h"
#include "../import.h"
#pragma comment(lib, "advapi32.lib")

namespace cw32
{
	DECLARE_HANDLE_WRAPPER(RegistryKey,
		DECLARE_METHOD(LONG, Close, RegCloseKey, 4, ())
		DECLARE_METHOD(LONG, Open, RegOpenKeyExW, 20, (const WCHAR* subKey, DWORD options, ACCESS_MASK desiredAccess, RegistryKey** result))
		DECLARE_METHOD(LONG, Create, RegCreateKeyExW, 36, (const WCHAR* subKey, DWORD reserved, WCHAR* className, DWORD options, ACCESS_MASK desiredAccess, SECURITY_ATTRIBUTES* security, RegistryKey** result, DWORD* disposition))
		DECLARE_METHOD(LONG, QueryValue, RegQueryValueExW, 24, (const WCHAR* valueName, DWORD* reserved, DWORD* type, BYTE* data, DWORD* dataSize))
		DECLARE_METHOD(LONG, SetValue, RegSetValueExW, 24, (const WCHAR* valueName, DWORD reserved, DWORD type, const BYTE* data, DWORD dataSize))
		DECLARE_METHOD(LONG, DeleteValue, RegDeleteValueW, 8, (const WCHAR* valueName))
		DECLARE_METHOD(LONG, DeleteSubkey, RegDeleteKeyW, 8, (const WCHAR* subKey))
		DECLARE_METHOD(LONG, EnumerateSubkey, RegEnumKeyExW, 32, (DWORD index, WCHAR* name, DWORD* nameLength, DWORD* reserved, WCHAR* className, DWORD* classLength, FILETIME* lastWriteTime))
		DECLARE_METHOD(LONG, EnumerateValue, RegEnumValueW, 32, (DWORD index, WCHAR* valueName, DWORD* valueNameLength, DWORD* reserved, DWORD* type, BYTE* data, DWORD* dataSize))
		DECLARE_METHOD(LONG, Flush, RegFlushKey, 4, ())
		DECLARE_METHOD(LONG, NotifyChange, RegNotifyChangeKeyValue, 20, (BOOL watchSubtree, DWORD filter, KernelObject* event, BOOL asynchronous))
		DECLARE_STATIC_METHOD(LONG, Connect, RegConnectRegistryW, 12, (const WCHAR* machineName, RegistryKey* key, RegistryKey** result))
		DECLARE_STATIC_METHOD(LONG, OpenCurrentUser, RegOpenCurrentUser, 8, (ACCESS_MASK desiredAccess, RegistryKey** result))
	)

	class Identity : public BaseHandle
	{
	public:
		DECLARE_STATIC_METHOD(BOOL, GetUserNameW, GetUserNameW, 8, (WCHAR* buffer, DWORD* size))
		DECLARE_STATIC_METHOD(BOOL, LookupAccountNameW, LookupAccountNameW, 28, (const WCHAR* systemName, const WCHAR* accountName, void* sid, DWORD* sidSize, WCHAR* referencedDomain, DWORD* domainSize, DWORD* use))
		DECLARE_STATIC_METHOD(BOOL, LookupAccountSidW, LookupAccountSidW, 28, (const WCHAR* systemName, const void* sid, WCHAR* name, DWORD* nameSize, WCHAR* domain, DWORD* domainSize, DWORD* use))
	};

	DECLARE_HANDLE_WRAPPER(AccessToken,
		DECLARE_METHOD(BOOL, GetInformation, GetTokenInformation, 20, (DWORD informationClass, void* information, DWORD informationLength, DWORD* returnLength))
		DECLARE_METHOD(BOOL, SetInformation, SetTokenInformation, 16, (DWORD informationClass, const void* information, DWORD informationLength))
		DECLARE_METHOD(BOOL, Duplicate, DuplicateTokenEx, 24, (ACCESS_MASK desiredAccess, SECURITY_ATTRIBUTES* attributes, DWORD impersonationLevel, DWORD tokenType, AccessToken** newToken))
		DECLARE_STATIC_METHOD(BOOL, OpenProcessToken, OpenProcessToken, 12, (Process* process, DWORD desiredAccess, AccessToken** token))
		DECLARE_STATIC_METHOD(BOOL, OpenThreadToken, OpenThreadToken, 16, (Thread* thread, DWORD desiredAccess, BOOL openAsSelf, AccessToken** token))
	)

	DECLARE_HANDLE_WRAPPER(Service,
		DECLARE_METHOD(BOOL, Close, CloseServiceHandle, 4, ())
		DECLARE_METHOD(BOOL, Start, StartServiceW, 12, (DWORD argumentCount, const WCHAR* const* arguments))
		DECLARE_METHOD(BOOL, Control, ControlService, 12, (DWORD control, void* status))
		DECLARE_METHOD(BOOL, QueryStatus, QueryServiceStatusEx, 20, (DWORD informationLevel, BYTE* buffer, DWORD bufferSize, DWORD* bytesNeeded))
	)

	DECLARE_HANDLE_WRAPPER(ServiceManager,
		DECLARE_METHOD(Service*, OpenService, OpenServiceW, 12, (const WCHAR* serviceName, DWORD desiredAccess))
		DECLARE_METHOD(BOOL, Close, CloseServiceHandle, 4, ())
		DECLARE_STATIC_METHOD(ServiceManager*, OpenSCManagerW, OpenSCManagerW, 12, (const WCHAR* machineName, const WCHAR* databaseName, DWORD desiredAccess))
	)
}
