#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/sys/uio.h"

#define BIONIC_AF_INET 2
#define BIONIC_AF_UNIX 1
#define BIONIC_AF_INET6 10
#define BIONIC_SOCK_STREAM 1
#define BIONIC_SOCK_DGRAM 2
#define BIONIC_SOCK_SEQPACKET 5
#define BIONIC_SOCK_NONBLOCK 00004000
#define BIONIC_SOCK_CLOEXEC 02000000
#define BIONIC_SOL_SOCKET 1
#define BIONIC_SO_REUSEADDR 2
#define BIONIC_SO_TYPE 3
#define BIONIC_SO_ERROR 4
#define BIONIC_SO_BROADCAST 6
#define BIONIC_SO_SNDBUF 7
#define BIONIC_SO_RCVBUF 8
#define BIONIC_SO_KEEPALIVE 9
#define BIONIC_SO_ACCEPTCONN 30
#define BIONIC_MSG_TRUNC 0x20
#define BIONIC_MSG_DONTWAIT 0x40

struct bionic_sockaddr {
    uint16_t sa_family;
    char sa_data[14];
};

typedef uint32_t bionic_socklen_t;

struct bionic_msghdr {
    void* msg_name;
    bionic_socklen_t msg_namelen;
    struct iovec* msg_iov;
    size_t msg_iovlen;
    void* msg_control;
    size_t msg_controllen;
    int msg_flags;
};

struct bionic_cmsghdr {
    size_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
};

#ifdef __cplusplus
extern "C" {
#endif

/* Windows source spellings avoid collision with the WinSock declarations.
 * The DLL also exports these functions under the Android names. */
BIONIC_API int bionic_socket(int domain, int type, int protocol);
BIONIC_API int bionic_socketpair(int domain, int type, int protocol, int fds[2]);
BIONIC_API int bionic_socket_import_protocol_info(const void* protocol_info, size_t size,
                                                  uint32_t transport_flags);
BIONIC_API struct bionic_cmsghdr* __cmsg_nxthdr(struct bionic_msghdr* message,
    struct bionic_cmsghdr* current);
BIONIC_API int bionic_bind(int fd, const struct bionic_sockaddr* address, bionic_socklen_t length);
BIONIC_API int bionic_connect(int fd, const struct bionic_sockaddr* address, bionic_socklen_t length);
BIONIC_API int bionic_listen(int fd, int backlog);
BIONIC_API int bionic_accept(int fd, struct bionic_sockaddr* address, bionic_socklen_t* length);
BIONIC_API int bionic_accept4(int fd, struct bionic_sockaddr* address, bionic_socklen_t* length,
                              int flags);
BIONIC_API int bionic_getsockname(int fd, struct bionic_sockaddr* address, bionic_socklen_t* length);
BIONIC_API int bionic_getpeername(int fd, struct bionic_sockaddr* address, bionic_socklen_t* length);
BIONIC_API int bionic_shutdown(int fd, int how);
BIONIC_API int64_t bionic_send(int fd, const void* buffer, size_t length, int flags);
BIONIC_API int64_t bionic_recv(int fd, void* buffer, size_t length, int flags);
BIONIC_API int64_t bionic_sendto(int fd, const void* buffer, size_t length, int flags,
                                  const struct bionic_sockaddr* address, bionic_socklen_t address_length);
BIONIC_API int64_t bionic_recvfrom(int fd, void* buffer, size_t length, int flags,
                                    struct bionic_sockaddr* address, bionic_socklen_t* address_length);
BIONIC_API int64_t bionic_sendmsg(int fd, const struct bionic_msghdr* message, int flags);
BIONIC_API int64_t bionic_recvmsg(int fd, struct bionic_msghdr* message, int flags);
BIONIC_API int bionic_getsockopt(int fd, int level, int option, void* value, bionic_socklen_t* length);
BIONIC_API int bionic_setsockopt(int fd, int level, int option, const void* value, bionic_socklen_t length);

#ifdef __cplusplus
}
#endif
