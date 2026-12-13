#pragma once
/* WinAnd membarrier: MEMBARRIER_CMD_QUERY only. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_membarrier(int cmd, int flags);
#ifdef __cplusplus
}
#endif
