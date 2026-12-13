#pragma once
/* WinAnd reboot shim. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_reboot(int magic);
#ifdef __cplusplus
}
#endif
