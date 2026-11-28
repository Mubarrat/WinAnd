#pragma once

#include "export.h"

#define SYS_NMLN 65

struct utsname {
    char sysname[SYS_NMLN], nodename[SYS_NMLN], release[SYS_NMLN];
    char version[SYS_NMLN], machine[SYS_NMLN], domainname[SYS_NMLN];
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int uname(struct utsname* info);

#ifdef __cplusplus
}
#endif
