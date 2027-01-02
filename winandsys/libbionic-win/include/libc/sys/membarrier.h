#pragma once
/* Process-private expedited memory barriers; query reports supported commands. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_membarrier(int cmd, int flags);
#ifdef __cplusplus
}
#endif
