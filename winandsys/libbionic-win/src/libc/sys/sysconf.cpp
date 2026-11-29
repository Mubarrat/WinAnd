#include <Windows.h>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include "libc/sys/sysinfo.h"
#include <string_view>

#include "libc/pthread.h"
#include "libc/sched.h"
#include "libc/stdlib.h"
#include "libc/unistd.h"
#include "libc/errno.h"

int get_nprocs_conf() {
    return static_cast<int>(GetMaximumProcessorCount(ALL_PROCESSOR_GROUPS));
}

int get_nprocs() {
    return static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
}

int getpid() {
    return static_cast<int>(GetCurrentProcessId());
}

int gettid() {
    return static_cast<int>(GetCurrentThreadId());
}

int __sched_cpucount(size_t size, const void* set) {
    const auto* bytes = static_cast<const unsigned char*>(set);
    int count = 0;
    for (size_t index = 0; index < size / sizeof(uint64_t); ++index) {
        uint64_t bits;
        std::memcpy(&bits, bytes + index * sizeof(bits), sizeof(bits));
        count += std::popcount(bits);
    }
    return count;
}

int sched_yield() {
    SwitchToThread();
    return 0;
}

namespace {
std::atomic<const char*> guest_program_name{};
}

void setprogname(const char* name) {
    const auto* slash = std::strrchr(name, '/');
    guest_program_name.store(slash ? slash + 1 : name, std::memory_order_relaxed);
}

const char* getprogname() {
    if (const auto* name = guest_program_name.load(std::memory_order_relaxed)) return name;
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
        return get_nprocs_conf();
    case _SC_NPROCESSORS_ONLN:
        return get_nprocs();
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
