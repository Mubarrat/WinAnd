#pragma once

#include <stdint.h>
#include "export.h"

#define EFD_SEMAPHORE 1
#define EFD_NONBLOCK 00004000
#define EFD_CLOEXEC 02000000

typedef uint64_t eventfd_t;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int eventfd(unsigned int initial_value, int flags);
BIONIC_API int eventfd_read(int fd, eventfd_t* value);
BIONIC_API int eventfd_write(int fd, eventfd_t value);

#ifdef __cplusplus
}
#endif
