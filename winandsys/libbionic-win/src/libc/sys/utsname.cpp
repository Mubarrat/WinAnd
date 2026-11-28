#include <Windows.h>
#include <cstdio>
#include "libc/sys/utsname.h"
#include "libc/errno.h"

int uname(utsname* info) {
    static_assert(sizeof(utsname) == 390);
    if (!info) { errno = 14; return -1; }
    *info = {};
    using VersionQuery = LONG (WINAPI*)(OSVERSIONINFOW*);
    const auto query = reinterpret_cast<VersionQuery>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (!query || query(&version) < 0) { errno = 5; return -1; }
    std::snprintf(info->sysname, SYS_NMLN, "Windows");
    std::snprintf(info->machine, SYS_NMLN, "x86_64");
    std::snprintf(info->release, SYS_NMLN, "%lu.%lu.%lu",
        version.dwMajorVersion, version.dwMinorVersion, version.dwBuildNumber);
    std::snprintf(info->version, SYS_NMLN, "Windows build %lu", version.dwBuildNumber);
    DWORD size = SYS_NMLN;
    GetComputerNameExA(ComputerNameDnsHostname, info->nodename, &size);
    size = SYS_NMLN;
    GetComputerNameExA(ComputerNameDnsDomain, info->domainname, &size);
    return 0;
}
