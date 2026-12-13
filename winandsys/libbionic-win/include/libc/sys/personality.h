#pragma once
/* WinAnd personality: ADDR_NO_RANDOMIZE bit only. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_personality(unsigned long personality);
#ifdef __cplusplus
}
#endif
