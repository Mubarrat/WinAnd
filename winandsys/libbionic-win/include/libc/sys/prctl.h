#pragma once

#include "export.h"

#define PR_SET_NAME 15
#define PR_GET_NAME 16
#define PR_SET_VMA 0x53564d41
#define PR_SET_VMA_ANON_NAME 0

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int prctl(int option, ...);
#ifdef __cplusplus
}
#endif
