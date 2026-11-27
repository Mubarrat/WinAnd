#include <Windows.h>

#include "libc/pthread.h"
#include "libc/unistd.h"
#include "libc/errno.h"

int getpid() {
    return static_cast<int>(GetCurrentProcessId());
}

int gettid() {
    return static_cast<int>(GetCurrentThreadId());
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
