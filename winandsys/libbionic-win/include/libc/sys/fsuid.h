#pragma once
/* WinAnd fsuid accessors return the effective uid. */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_setfsuid(int uid);
BIONIC_API int bionic_setfsgid(int gid);
#ifdef __cplusplus
}
#endif
