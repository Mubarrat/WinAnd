#pragma once

#include "libc/locale.h"

#define BIONIC_CODESET 1

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API char* nl_langinfo(int item);

#ifdef __cplusplus
}
#endif
