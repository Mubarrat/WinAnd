#pragma once

#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

// Android's x86-64 unsigned long is 64 bits, unlike Windows unsigned long.
BIONIC_API uint64_t getauxval(uint64_t type);

#ifdef __cplusplus
}
#endif
