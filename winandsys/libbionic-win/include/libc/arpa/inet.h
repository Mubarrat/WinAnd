#pragma once

#include "libc/sys/socket.h"

#ifdef s_addr
#undef s_addr
#endif

struct bionic_in_addr {
    uint32_t s_addr;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API uint32_t bionic_inet_addr(const char* text);
BIONIC_API int bionic_inet_aton(const char* text, struct bionic_in_addr* address);
BIONIC_API char* bionic_inet_ntoa(struct bionic_in_addr address);
BIONIC_API int bionic_inet_pton(int family, const char* text, void* address);
BIONIC_API const char* bionic_inet_ntop(int family, const void* address, char* text,
                                       bionic_socklen_t capacity);

BIONIC_API uint32_t bionic_htonl(uint32_t value);
BIONIC_API uint16_t bionic_htons(uint16_t value);
BIONIC_API uint32_t bionic_ntohl(uint32_t value);
BIONIC_API uint16_t bionic_ntohs(uint16_t value);
BIONIC_API uint32_t bionic_inet_network(const char* text);
BIONIC_API struct bionic_in_addr bionic_inet_makeaddr(uint32_t network, uint32_t host);
BIONIC_API uint32_t bionic_inet_lnaof(struct bionic_in_addr address);
BIONIC_API uint32_t bionic_inet_netof(struct bionic_in_addr address);
BIONIC_API int bionic_inet_nsap_addr(const char* text, unsigned char* address, int length);
BIONIC_API char* bionic_inet_nsap_ntoa(int length, const unsigned char* address);

#ifdef __cplusplus
}
#endif
// Guest-facing renames. Host TUs that still need WinSock's htonl define
// WINAND_BIONIC_NATIVE_INTERFACE_NAMES before including this header (same
// convention as net/if.h); without the guard the SysV guest wrappers would
// be called with the MSVC ABI and corrupt the stack.
#ifndef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#define htonl bionic_htonl
#define htons bionic_htons
#define ntohl bionic_ntohl
#define ntohs bionic_ntohs
#define inet_network bionic_inet_network
#define inet_makeaddr bionic_inet_makeaddr
#define inet_lnaof bionic_inet_lnaof
#define inet_netof bionic_inet_netof
#define inet_nsap_addr bionic_inet_nsap_addr
#define inet_nsap_ntoa bionic_inet_nsap_ntoa
#endif
