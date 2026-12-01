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

#ifdef __cplusplus
}
#endif
