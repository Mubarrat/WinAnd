#pragma once

#include <stddef.h>
#include <stdint.h>
#include "export.h"

struct group {
    char* gr_name;
    char* gr_passwd;
    uint32_t gr_gid;
    char** gr_mem;
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API struct group* getgrnam(const char* name);
BIONIC_API struct group* getgrgid(uint32_t gid);
BIONIC_API int getgrnam_r(const char* name, struct group* entry, char* buffer, size_t size, struct group** result);
BIONIC_API int getgrgid_r(uint32_t gid, struct group* entry, char* buffer, size_t size, struct group** result);
#ifdef __cplusplus
}
#endif
