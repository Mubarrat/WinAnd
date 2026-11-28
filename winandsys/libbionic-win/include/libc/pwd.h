#pragma once

#include <stdint.h>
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
#ifdef __cplusplus
}
#endif
