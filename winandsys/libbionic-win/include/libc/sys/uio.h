#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

struct iovec {
    void* iov_base;
    size_t iov_len;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int64_t readv(int fd, const struct iovec* buffers, int count);
BIONIC_API int64_t writev(int fd, const struct iovec* buffers, int count);
BIONIC_API int64_t process_vm_readv(int pid, const struct iovec* local, unsigned long long local_count,
                                   const struct iovec* remote, unsigned long long remote_count,
                                   unsigned long long flags);
BIONIC_API int64_t preadv(int fd, const struct iovec* buffers, int count, int64_t offset);
BIONIC_API int64_t pwritev(int fd, const struct iovec* buffers, int count, int64_t offset);
BIONIC_API int64_t preadv64(int fd, const struct iovec* buffers, int count, int64_t offset);
BIONIC_API int64_t pwritev64(int fd, const struct iovec* buffers, int count, int64_t offset);
BIONIC_API int64_t preadv2(int fd, const struct iovec* buffers, int count, int64_t offset, int flags);
BIONIC_API int64_t pwritev2(int fd, const struct iovec* buffers, int count, int64_t offset, int flags);
BIONIC_API int64_t preadv64v2(int fd, const struct iovec* buffers, int count, int64_t offset, int flags);
BIONIC_API int64_t pwritev64v2(int fd, const struct iovec* buffers, int count, int64_t offset, int flags);

#ifdef __cplusplus
}
#endif
