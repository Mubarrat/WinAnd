#pragma once
/* WinAnd klogctl shim. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_klogctl(int type, char* buffer, int length);
#ifdef __cplusplus
}
#endif
