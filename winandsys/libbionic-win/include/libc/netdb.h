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

struct bionic_servent {
    char* s_name;
    char** s_aliases;
    int s_port;
    char* s_proto;
};

struct bionic_netent {
    char* n_name;
    char** n_aliases;
    int n_addrtype;
    uint32_t n_net;
};

extern "C" BIONIC_API int* __h_errno_location(void);
#define h_errno (*__h_errno_location())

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
BIONIC_API struct bionic_hostent* bionic_gethostbyname2(const char* name, int family);
BIONIC_API struct bionic_hostent* bionic_gethostbyaddr(const void* address, int length, int family);
BIONIC_API int bionic_gethostbyname_r(const char* name, struct bionic_hostent* entry, char* buffer, size_t length, struct bionic_hostent** result, int* h_errnop);
BIONIC_API int bionic_gethostbyname2_r(const char* name, int family, struct bionic_hostent* entry, char* buffer, size_t length, struct bionic_hostent** result, int* h_errnop);
BIONIC_API int bionic_gethostbyaddr_r(const void* address, int length, int family, struct bionic_hostent* entry, char* buffer, size_t blength, struct bionic_hostent** result, int* h_errnop);
BIONIC_API struct bionic_hostent* bionic_gethostent(void);
BIONIC_API void bionic_sethostent(int stayopen);
BIONIC_API void bionic_endhostent(void);
BIONIC_API struct bionic_servent* bionic_getservbyname(const char* name, const char* proto);
BIONIC_API struct bionic_servent* bionic_getservbyport(int port, const char* proto);
BIONIC_API struct bionic_servent* bionic_getservent(void);
BIONIC_API void bionic_setservent(int stayopen);
BIONIC_API void bionic_endservent(void);
BIONIC_API struct bionic_protoent* bionic_getprotobyname(const char* name);
BIONIC_API struct bionic_protoent* bionic_getprotobynumber(int number);
BIONIC_API struct bionic_protoent* bionic_getprotoent(void);
BIONIC_API void bionic_setprotoent(int stayopen);
BIONIC_API void bionic_endprotoent(void);
BIONIC_API struct bionic_netent* bionic_getnetbyname(const char* name);
BIONIC_API struct bionic_netent* bionic_getnetbyaddr(uint32_t net, int type);
BIONIC_API struct bionic_netent* bionic_getnetent(void);
BIONIC_API void bionic_setnetent(int stayopen);
BIONIC_API void bionic_endnetent(void);
BIONIC_API void bionic_herror(const char* message);
BIONIC_API const char* bionic_hstrerror(int error);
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

#ifndef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#define getnameinfo bionic_getnameinfo
#define gethostbyname bionic_gethostbyname
#define gethostbyname2 bionic_gethostbyname2
#define gethostbyaddr bionic_gethostbyaddr
#define gethostbyname_r bionic_gethostbyname_r
#define gethostbyname2_r bionic_gethostbyname2_r
#define gethostbyaddr_r bionic_gethostbyaddr_r
#define gethostent bionic_gethostent
#define sethostent bionic_sethostent
#define endhostent bionic_endhostent
#define getservbyname bionic_getservbyname
#define getservbyport bionic_getservbyport
#define getservent bionic_getservent
#define setservent bionic_setservent
#define endservent bionic_endservent
#define getprotobyname bionic_getprotobyname
#define getprotobynumber bionic_getprotobynumber
#define getprotoent bionic_getprotoent
#define setprotoent bionic_setprotoent
#define endprotoent bionic_endprotoent
#define getnetbyname bionic_getnetbyname
#define getnetbyaddr bionic_getnetbyaddr
#define getnetent bionic_getnetent
#define setnetent bionic_setnetent
#define endnetent bionic_endnetent
#define herror bionic_herror
#define hstrerror bionic_hstrerror
#endif
