#pragma once
/* WinAnd ether helpers. */
#include "net/ethernet.h"
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API unsigned char* bionic_ether_aton(const char* string, unsigned char* addr);
BIONIC_API char* bionic_ether_ntoa(const unsigned char* addr);
BIONIC_API unsigned char* bionic_ether_aton_r(const char* string, unsigned char* addr);
BIONIC_API char* bionic_ether_ntoa_r(const unsigned char* addr, char* buffer);
#ifdef __cplusplus
}
#endif
