#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#define GRND_NONBLOCK 0x0001
#define GRND_RANDOM 0x0002
#define GRND_INSECURE 0x0004

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int64_t getrandom(void* buffer, size_t size, unsigned int flags);
BIONIC_API int getentropy(void* buffer, size_t size);

#ifdef __cplusplus
}
#endif
