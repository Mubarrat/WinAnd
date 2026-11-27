#include "libc/sys/auxv.h"
#include "libc/errno.h"

#include <windows.h>

uint64_t getauxval(uint64_t type) {
    constexpr uint64_t page_size = 6; // AT_PAGESZ
    if (type == page_size) {
        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        return system.dwPageSize;
    }
    *__errno() = 2; // Linux ENOENT
    return 0;
}
