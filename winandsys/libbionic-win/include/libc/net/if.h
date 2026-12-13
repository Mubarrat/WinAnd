#pragma once

#include "export.h"

#define BIONIC_IF_NAMESIZE 16

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API unsigned bionic_if_nametoindex(const char* name);
BIONIC_API char* bionic_if_indextoname(unsigned index, char* name);
struct bionic_if_nameindex { unsigned if_index; char* if_name; };
BIONIC_API struct bionic_if_nameindex* bionic_if_nameindex(void);
BIONIC_API void bionic_if_freenameindex(struct bionic_if_nameindex* entries);

#ifdef __cplusplus
}
#endif

#ifndef WINAND_BIONIC_NATIVE_INTERFACE_NAMES
#define IF_NAMESIZE BIONIC_IF_NAMESIZE
#define IFNAMSIZ IF_NAMESIZE
#define if_nametoindex bionic_if_nametoindex
#define if_indextoname bionic_if_indextoname
#define if_nameindex bionic_if_nameindex
#define if_freenameindex bionic_if_freenameindex
#endif
