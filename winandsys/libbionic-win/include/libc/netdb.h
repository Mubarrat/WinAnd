#pragma once

#include "libc/sys/socket.h"

#define BIONIC_AI_PASSIVE 0x1
#define BIONIC_AI_CANONNAME 0x2
#define BIONIC_AI_NUMERICHOST 0x4
#define BIONIC_AI_NUMERICSERV 0x8
#define BIONIC_AI_ALL 0x100
#define BIONIC_AI_ADDRCONFIG 0x400
#define BIONIC_AI_V4MAPPED 0x800
#define BIONIC_NI_NOFQDN 0x01
#define BIONIC_NI_NUMERICHOST 0x02
#define BIONIC_NI_NAMEREQD 0x04
#define BIONIC_NI_NUMERICSERV 0x08
#define BIONIC_NI_DGRAM 0x10

struct bionic_hostent {
    char* h_name;
    char** h_aliases;
    int h_addrtype, h_length;
    char** h_addr_list;
};

struct bionic_protoent {
    char* p_name;
    char** p_aliases;
    int p_proto;
};

struct bionic_addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    bionic_socklen_t ai_addrlen;
    char* ai_canonname;
    struct bionic_sockaddr* ai_addr;
    struct bionic_addrinfo* ai_next;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API struct bionic_hostent* bionic_gethostbyname(const char* name);
BIONIC_API struct bionic_protoent* bionic_getprotobyname(const char* name);
BIONIC_API int bionic_getaddrinfo(const char* node, const char* service,
    const struct bionic_addrinfo* hints, struct bionic_addrinfo** result);
BIONIC_API int android_getaddrinfofornet(const char* node, const char* service,
    const struct bionic_addrinfo* hints, unsigned netid, unsigned mark,
    struct bionic_addrinfo** result);
BIONIC_API int bionic_getnameinfo(const struct bionic_sockaddr* address,
    bionic_socklen_t address_length, char* host, bionic_socklen_t host_length,
    char* service, bionic_socklen_t service_length, int flags);
BIONIC_API void bionic_freeaddrinfo(struct bionic_addrinfo* result);
BIONIC_API const char* bionic_gai_strerror(int error);

#ifdef __cplusplus
}
#endif

#define getnameinfo bionic_getnameinfo
