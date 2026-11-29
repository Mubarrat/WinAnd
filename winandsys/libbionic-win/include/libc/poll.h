#pragma once

#include "export.h"
#include "libc/signal.h"
#include "libc/time.h"

#define POLLIN 0x001
#define POLLPRI 0x002
#define POLLOUT 0x004
#define POLLERR 0x008
#define POLLHUP 0x010
#define POLLNVAL 0x020
#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200
#define POLLRDHUP 0x2000

typedef unsigned int nfds_t;
struct pollfd {
    int fd;
    short events;
    short revents;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int poll(struct pollfd* fds, nfds_t count, int timeout);
BIONIC_API int ppoll(struct pollfd* fds, nfds_t count, const struct bionic_timespec* timeout,
                     const bionic_sigset_t* mask);

#ifdef __cplusplus
}
#endif
