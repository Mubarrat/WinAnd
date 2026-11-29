#pragma once

#include <stdint.h>
#include "export.h"

struct sysinfo {
    int64_t uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram, totalswap, freeswap;
    uint16_t procs, pad;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int sysinfo(struct sysinfo* result);
BIONIC_API int get_nprocs_conf(void);
BIONIC_API int get_nprocs(void);
#ifdef __cplusplus
}
#endif
