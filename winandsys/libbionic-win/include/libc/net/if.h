#pragma once

#include "export.h"

#define BIONIC_IF_NAMESIZE 16

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API unsigned bionic_if_nametoindex(const char* name);
BIONIC_API char* bionic_if_indextoname(unsigned index, char* name);

#ifdef __cplusplus
}
#endif

#ifndef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#define IF_NAMESIZE BIONIC_IF_NAMESIZE
#define IFNAMSIZ IF_NAMESIZE
#define if_nametoindex bionic_if_nametoindex
#define if_indextoname bionic_if_indextoname
#endif
