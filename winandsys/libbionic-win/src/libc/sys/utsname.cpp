#include <Windows.h>
#include <cstdio>
#include <cstring>
#include "libc/bionic_config.h"
#include "libc/unistd.h"
#include "libc/sys/utsname.h"
#include "libc/errno.h"

int bionic_gethostname(char* name, size_t capacity) {
    if (!name) { errno = 14; return -1; }
    const auto spoofed = bionic::exposure_config().hostname;
    if (!spoofed.empty()) {
        if (capacity <= spoofed.size()) { errno = 36; return -1; }
        std::memcpy(name, spoofed.c_str(), spoofed.size() + 1);
        return 0;
    }
    char hostname[256]{};
    DWORD length = sizeof(hostname);
    if (!GetComputerNameExA(ComputerNameDnsHostname, hostname, &length)) {
        errno = 5;
        return -1;
    }
    if (capacity <= length) { errno = 36; return -1; }
    std::memcpy(name, hostname, length + 1);
    return 0;
}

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
    // Guest feature gates use Linux release numbers. Keep the baseline below
    // ART's membarrier and newer mmap paths until those behaviors are available.
    const auto exposure = bionic::exposure_config();
    std::snprintf(info->sysname, SYS_NMLN, "Linux");
    std::snprintf(info->machine, SYS_NMLN, "x86_64");
    std::snprintf(info->release, SYS_NMLN, "%s",
                  exposure.uname_release.empty() ? "4.13.0-winand" : exposure.uname_release.c_str());
    std::snprintf(info->version, SYS_NMLN, "WinAnd on Windows build %lu", version.dwBuildNumber);
    DWORD size = SYS_NMLN;
    const int saved = errno;
    bionic_gethostname(info->nodename, sizeof(info->nodename));
    errno = saved;
    GetComputerNameExA(ComputerNameDnsDomain, info->domainname, &size);
    return 0;
}
