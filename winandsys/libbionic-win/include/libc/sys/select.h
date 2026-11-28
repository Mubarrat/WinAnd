#pragma once
#include "libc/sys/time.h"

typedef struct { uint64_t bits[16]; } bionic_fd_set;

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_select(int count, bionic_fd_set* read_set, bionic_fd_set* write_set,
                             bionic_fd_set* except_set, struct bionic_timeval* timeout);
BIONIC_API int __FD_ISSET_chk(int fd, const bionic_fd_set* set, size_t capacity);
BIONIC_API void __FD_SET_chk(int fd, bionic_fd_set* set, size_t capacity);
#ifdef __cplusplus
}
#endif
