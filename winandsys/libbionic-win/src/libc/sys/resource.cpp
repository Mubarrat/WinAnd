#include <Windows.h>
#include <Psapi.h>
#include <algorithm>
#include <cstring>

#include "libc/sched.h"
#include "libc/sys/resource.h"
#include "libc/vfs/mapping.h"
#include "libc/errno.h"

namespace {

int fail(int error) {
    errno = error;
    return -1;
}

struct ThreadHandle {
    HANDLE owned = nullptr;
    HANDLE value;

    ThreadHandle(uint32_t id, DWORD access) {
        if (!id || id == GetCurrentThreadId() || id == GetCurrentProcessId()) {
            value = GetCurrentThread();
        } else {
            owned = OpenThread(access | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
            value = owned;
            if (value && GetProcessIdOfThread(value) != GetCurrentProcessId()) value = nullptr;
        }
    }
    ~ThreadHandle() { if (owned) CloseHandle(owned); }
};

struct Priority {
    int guest;
    int native;
};

constexpr Priority priorities[] = {
    {-20, THREAD_PRIORITY_TIME_CRITICAL}, {-10, THREAD_PRIORITY_HIGHEST},
    {-5, THREAD_PRIORITY_ABOVE_NORMAL}, {0, THREAD_PRIORITY_NORMAL},
    {5, THREAD_PRIORITY_BELOW_NORMAL}, {10, THREAD_PRIORITY_LOWEST}, {19, THREAD_PRIORITY_IDLE}
};

bionic_timeval cpu_time(const FILETIME& value) {
    const auto micros = ((uint64_t{value.dwHighDateTime} << 32) | value.dwLowDateTime) / 10;
    return {static_cast<int64_t>(micros / 1000000), static_cast<int64_t>(micros % 1000000)};
}

} // namespace

int getrlimit(int resource, struct rlimit* limit) {
    if (!limit) return fail(14);
    uint64_t ceiling;
    switch (resource) {
    case RLIMIT_NOFILE:
        ceiling = bionic::vfs::descriptor_limit();
        break;
    case RLIMIT_STACK: {
        const auto* image = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
        if (!image) return fail(5);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
        const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
        ceiling = pe->OptionalHeader.SizeOfStackReserve;
        break;
    }
    default:
        return fail(resource >= 0 && resource < 16 ? 95 : 22);
    }
    *limit = {ceiling, ceiling};
    return 0;
}

int getrlimit64(int resource, struct rlimit64* limit) {
    if (!limit) return fail(14);
    struct rlimit value{};
    const int result = getrlimit(resource, &value);
    if (result == 0) *limit = {value.rlim_cur, value.rlim_max};
    return result;
}

int setrlimit(int resource, const struct rlimit* limit) {
    if (!limit) return fail(14);
    if (limit->rlim_cur > limit->rlim_max) return fail(22);
    struct rlimit current{};
    if (const int result = getrlimit(resource, &current); result != 0) return result;
    if (limit->rlim_max > current.rlim_max) return fail(1);
    if (limit->rlim_cur != current.rlim_cur || limit->rlim_max != current.rlim_max)
        return fail(95);
    return 0;
}

int setrlimit64(int resource, const struct rlimit64* limit) {
    if (!limit) return fail(14);
    const struct rlimit value{limit->rlim_cur, limit->rlim_max};
    return setrlimit(resource, &value);
}

int getrusage(int who, bionic_rusage* usage) {
    static_assert(sizeof(bionic_rusage) == 144 && offsetof(bionic_rusage, ru_maxrss) == 32);
    if (!usage) return fail(14);
    if (who != RUSAGE_SELF && who != RUSAGE_THREAD)
        return fail(who == RUSAGE_CHILDREN ? 95 : 22);
    FILETIME created, exited, kernel, user;
    const bool thread = who == RUSAGE_THREAD;
    const auto ok = thread ? GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)
        : GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    if (!ok) return fail(bionic::vfs::errno_from_windows(GetLastError()));
    bionic_rusage result{};
    result.ru_utime = cpu_time(user);
    result.ru_stime = cpu_time(kernel);
    PROCESS_MEMORY_COUNTERS memory{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)))
        result.ru_maxrss = static_cast<int64_t>(memory.PeakWorkingSetSize / 1024);
    *usage = result;
    return 0;
}

int getpriority(int which, uint32_t who) {
    if (which != PRIO_PROCESS) return fail(which == 1 || which == 2 ? 95 : 22);
    const ThreadHandle thread(who, 0);
    if (!thread.value) return fail(3);
    const auto priority = GetThreadPriority(thread.value);
    if (priority == THREAD_PRIORITY_ERROR_RETURN)
        return fail(bionic::vfs::errno_from_windows(GetLastError()));
    for (const auto& level : priorities)
        if (priority == level.native) return level.guest;
    return fail(95);
}

int setpriority(int which, uint32_t who, int priority) {
    if (which != PRIO_PROCESS) return fail(which == 1 || which == 2 ? 95 : 22);
    const ThreadHandle thread(who, THREAD_SET_INFORMATION);
    if (!thread.value) return fail(3);
    const int desired = std::clamp(priority, -20, 19);
    const auto& best = *std::ranges::min_element(priorities, {}, [desired](const Priority& item) {
        const int delta = desired - item.guest;
        return delta < 0 ? -delta : delta;
    });
    return SetThreadPriority(thread.value, best.native) ? 0
        : fail(bionic::vfs::errno_from_windows(GetLastError()));
}

int sched_getaffinity(int thread, size_t size, void* mask) {
    if (!mask) return fail(14);
    if (thread < 0 || size < sizeof(KAFFINITY) || size % sizeof(KAFFINITY)) return fail(22);
    if (GetActiveProcessorGroupCount() != 1) return fail(95);
    const ThreadHandle target(static_cast<uint32_t>(thread), THREAD_QUERY_INFORMATION);
    if (!target.value) return fail(3);
    GROUP_AFFINITY affinity{};
    if (!GetThreadGroupAffinity(target.value, &affinity))
        return fail(bionic::vfs::errno_from_windows(GetLastError()));
    std::memset(mask, 0, size);
    std::memcpy(mask, &affinity.Mask, sizeof(affinity.Mask));
    return 0;
}

int sched_setaffinity(int thread, size_t size, const void* mask) {
    if (!mask) return fail(14);
    if (thread < 0 || size < sizeof(KAFFINITY) || size % sizeof(KAFFINITY)) return fail(22);
    if (GetActiveProcessorGroupCount() != 1) return fail(95);
    const ThreadHandle target(static_cast<uint32_t>(thread), THREAD_SET_INFORMATION | THREAD_QUERY_INFORMATION);
    if (!target.value) return fail(3);
    GROUP_AFFINITY affinity{};
    std::memcpy(&affinity.Mask, mask, sizeof(affinity.Mask));
    DWORD_PTR allowed = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system))
        return fail(bionic::vfs::errno_from_windows(GetLastError()));
    affinity.Mask &= allowed;
    if (!affinity.Mask) return fail(22);
    GROUP_AFFINITY previous{};
    return SetThreadGroupAffinity(target.value, &affinity, &previous) ? 0
        : fail(bionic::vfs::errno_from_windows(GetLastError()));
}

int sched_getcpu() {
    PROCESSOR_NUMBER processor{};
    GetCurrentProcessorNumberEx(&processor);
    int index = processor.Number;
    for (WORD group = 0; group < processor.Group; ++group)
        index += static_cast<int>(GetMaximumProcessorCount(group));
    return index;
}

int sched_getscheduler(int thread) {
    if (thread < 0) return fail(22);
    const ThreadHandle target(static_cast<uint32_t>(thread), 0);
    if (!target.value) return fail(3);
    return 0; // SCHED_OTHER is the guest policy for ordinary WinAnd threads.
}

int sched_getparam(int thread, sched_param* param) {
    if (!param) return fail(22);
    if (sched_getscheduler(thread) < 0) return -1;
    param->sched_priority = 0;
    return 0;
}

int sched_get_priority_min(int policy) {
    switch (policy) {
    case 1: case 2: return 1; // FIFO, RR
    case 0: case 3: case 5: case 6: return 0; // OTHER, BATCH, IDLE, DEADLINE
    default: return fail(22);
    }
}

int sched_get_priority_max(int policy) {
    const int minimum = sched_get_priority_min(policy);
    return minimum == 1 ? 99 : minimum;
}

int sched_setscheduler(int thread, int policy, const sched_param* param) {
    if (!param || thread < 0) return fail(22);
    const int minimum = sched_get_priority_min(policy);
    if (minimum < 0) return -1;
    if (param->sched_priority < minimum || param->sched_priority > sched_get_priority_max(policy))
        return fail(22);
    if (sched_getscheduler(thread) < 0) return -1;
    return policy == 0 ? 0 : fail(95);
}
