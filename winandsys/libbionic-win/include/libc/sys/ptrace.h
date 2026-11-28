#pragma once

#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int64_t ptrace(int request, ...);
#ifdef __cplusplus
}
#endif
