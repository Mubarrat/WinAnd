#pragma once

#include <stdint.h>
#include <stddef.h>
#include "export.h"

struct passwd {
    char* pw_name;
    char* pw_passwd;
    uint32_t pw_uid;
    uint32_t pw_gid;
    char* pw_gecos;
    char* pw_dir;
    char* pw_shell;
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API struct passwd* getpwnam(const char* name);
BIONIC_API struct passwd* getpwuid(uint32_t uid);
BIONIC_API int getpwnam_r(const char* name, struct passwd* entry, char* buffer, size_t size, struct passwd** result);
BIONIC_API int getpwuid_r(uint32_t uid, struct passwd* entry, char* buffer, size_t size, struct passwd** result);
#ifdef __cplusplus
}
#endif
