#include <Windows.h>
#include <array>
#include <string_view>

#include "libc/pthread.h"
#include "libc/sched.h"
#include "libc/stdlib.h"
#include "libc/unistd.h"
#include "libc/errno.h"

int getpid() {
    return static_cast<int>(GetCurrentProcessId());
}

int gettid() {
    return static_cast<int>(GetCurrentThreadId());
}

int sched_yield() {
    SwitchToThread();
    return 0;
}

const char* getprogname() {
    static const auto program = [] {
        wchar_t path[32768];
        std::array<char, 32768 * 3> result{};
        const DWORD count = GetModuleFileNameW(nullptr, path, 32768);
        if (!count || count >= 32768) return result;
        const std::wstring_view full(path, count);
        const auto name = full.substr(full.find_last_of(L"\\/") + 1);
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(),
            static_cast<int>(name.size()), result.data(), static_cast<int>(result.size() - 1),
            nullptr, nullptr);
        return result;
    }();
    return program.data();
}

int getpagesize() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return static_cast<int>(info.dwPageSize);
}

int64_t sysconf(int name) {
    switch (name) {
    case _SC_CLK_TCK:
        return 100;
    case _SC_IOV_MAX:
        return 1024;
    case _SC_PAGESIZE:
    case _SC_PAGE_SIZE:
        return getpagesize();
    case _SC_THREAD_DESTRUCTOR_ITERATIONS:
        return PTHREAD_DESTRUCTOR_ITERATIONS;
    case _SC_THREAD_KEYS_MAX:
        return PTHREAD_KEYS_MAX;
    case _SC_THREAD_STACK_MIN:
        return PTHREAD_STACK_MIN;
    case _SC_NPROCESSORS_CONF:
        return GetMaximumProcessorCount(ALL_PROCESSOR_GROUPS);
    case _SC_NPROCESSORS_ONLN:
        return GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    case _SC_PHYS_PAGES:
    case _SC_AVPHYS_PAGES: {
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        if (!GlobalMemoryStatusEx(&memory)) {
            errno = 5;
            return -1;
        }
        const auto bytes = name == _SC_PHYS_PAGES ? memory.ullTotalPhys : memory.ullAvailPhys;
        return static_cast<int64_t>(bytes / getpagesize());
    }
    default:
        errno = 22;
        return -1;
    }
}
