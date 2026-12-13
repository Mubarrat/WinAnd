#pragma once

#include <stdint.h>
#include "export.h"
#include "libc/time.h"
#include "libc/signal.h"

#define EPOLLIN 0x001U
#define EPOLLPRI 0x002U
#define EPOLLOUT 0x004U
#define EPOLLERR 0x008U
#define EPOLLHUP 0x010U
#define EPOLLNVAL 0x020U
#define EPOLLRDNORM 0x040U
#define EPOLLRDBAND 0x080U
#define EPOLLWRNORM 0x100U
#define EPOLLWRBAND 0x200U
#define EPOLLMSG 0x400U
#define EPOLLRDHUP 0x2000U
#define EPOLLEXCLUSIVE (1U << 28)
#define EPOLLWAKEUP (1U << 29)
#define EPOLLONESHOT (1U << 30)
#define EPOLLET (1U << 31)
#define EPOLL_CLOEXEC 02000000
#define EPOLL_CTL_ADD 1
#define EPOLL_CTL_DEL 2
#define EPOLL_CTL_MOD 3

typedef union epoll_data {
    void* ptr;
    int fd;
    uint32_t u32;
    uint64_t u64;
} epoll_data_t;

#pragma pack(push, 1)
struct epoll_event {
    uint32_t events;
    epoll_data_t data;
};
#pragma pack(pop)

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int epoll_create(int size);
BIONIC_API int epoll_create1(int flags);
BIONIC_API int epoll_ctl(int epoll_fd, int operation, int fd, struct epoll_event* event);
BIONIC_API int epoll_wait(int epoll_fd, struct epoll_event* events, int count, int timeout);

BIONIC_API int bionic_epoll_pwait(int epoll_fd, struct epoll_event* events, int count, int timeout_ms, const bionic_sigset_t* mask);
BIONIC_API int bionic_epoll_pwait64(int epoll_fd, struct epoll_event* events, int count, int timeout_ms, const bionic_sigset_t* mask);
BIONIC_API int bionic_epoll_pwait2(int epoll_fd, struct epoll_event* events, int count, const struct bionic_timespec* timeout, const bionic_sigset_t* mask);
BIONIC_API int bionic_epoll_pwait2_64(int epoll_fd, struct epoll_event* events, int count, const struct bionic_timespec* timeout, const bionic_sigset_t* mask);
#ifdef __cplusplus
}
#endif
#define epoll_pwait bionic_epoll_pwait
#define epoll_pwait64 bionic_epoll_pwait64
#define epoll_pwait2 bionic_epoll_pwait2
#define epoll_pwait2_64 bionic_epoll_pwait2_64
