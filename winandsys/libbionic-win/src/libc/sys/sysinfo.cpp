#include <Windows.h>
#include <Psapi.h>
#include <cstddef>

#include "libc/sys/sysinfo.h"
#include "libc/errno.h"

int sysinfo(struct sysinfo* result) {
    static_assert(sizeof(struct sysinfo) == 112 && offsetof(struct sysinfo, mem_unit) == 104);
    if (!result) { errno = 14; return -1; }
    PERFORMANCE_INFORMATION performance{};
    if (!K32GetPerformanceInfo(&performance, sizeof(performance))) { errno = 5; return -1; }
    struct sysinfo value{};
    value.uptime = static_cast<int64_t>(GetTickCount64() / 1000);
    value.totalram = static_cast<uint64_t>(performance.PhysicalTotal) * performance.PageSize;
    value.freeram = static_cast<uint64_t>(performance.PhysicalAvailable) * performance.PageSize;
    value.procs = static_cast<uint16_t>(performance.ProcessCount > UINT16_MAX
                                      ? UINT16_MAX : performance.ProcessCount);
    // Windows commit accounting does not expose Linux swap or load averages.
    value.mem_unit = 1;
    *result = value;
    return 0;
}
