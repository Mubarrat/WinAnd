#pragma once

#include "libc/stdio.h"

#define FSETLOCKING_QUERY 0
#define FSETLOCKING_INTERNAL 1
#define FSETLOCKING_BYCALLER 2

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int __fsetlocking(bionic_stream* stream, int type);

#ifdef __cplusplus
}
#endif
