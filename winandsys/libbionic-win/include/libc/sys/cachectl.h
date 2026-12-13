#pragma once
/* WinAnd cachectl: no-op cache maintenance. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_cacheflush(void* start, int length, int cache);
#ifdef __cplusplus
}
#endif
