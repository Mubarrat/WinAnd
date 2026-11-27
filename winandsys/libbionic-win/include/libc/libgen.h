#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API char* basename(const char* path);
BIONIC_API char* dirname(const char* path);

#ifdef __cplusplus
}
#endif
