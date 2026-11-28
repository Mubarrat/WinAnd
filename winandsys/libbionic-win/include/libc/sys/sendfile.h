#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int64_t sendfile(int out_fd, int in_fd, int64_t* offset, size_t count);
BIONIC_API int64_t sendfile64(int out_fd, int in_fd, int64_t* offset, size_t count);

#ifdef __cplusplus
}
#endif
