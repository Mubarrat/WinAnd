#pragma once

#include "libc/sys/socket.h"
#include "export.h"

struct bionic_ifaddrs {
    struct bionic_ifaddrs* ifa_next;
    char* ifa_name;
    unsigned int ifa_flags;
    struct bionic_sockaddr* ifa_addr;
    struct bionic_sockaddr* ifa_netmask;
    struct bionic_sockaddr* ifa_broadaddr;
    struct bionic_sockaddr* ifa_dstaddr;
    void* ifa_data;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int bionic_getifaddrs(struct bionic_ifaddrs** result);
BIONIC_API void bionic_freeifaddrs(struct bionic_ifaddrs* addresses);

#ifdef __cplusplus
}
#endif

#define ifaddrs bionic_ifaddrs
#define getifaddrs bionic_getifaddrs
#define freeifaddrs bionic_freeifaddrs
