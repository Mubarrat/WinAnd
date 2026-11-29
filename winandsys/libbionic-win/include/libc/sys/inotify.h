#pragma once

#include <stdint.h>
#include "export.h"

struct inotify_event {
    int32_t wd;
    uint32_t mask, cookie, len;
    char name[];
};

#define IN_MODIFY 0x00000002U
#define IN_ATTRIB 0x00000004U
#define IN_MOVED_FROM 0x00000040U
#define IN_MOVED_TO 0x00000080U
#define IN_CREATE 0x00000100U
#define IN_DELETE 0x00000200U
#define IN_Q_OVERFLOW 0x00004000U
#define IN_IGNORED 0x00008000U
#define IN_ONLYDIR 0x01000000U
#define IN_DONT_FOLLOW 0x02000000U
#define IN_MASK_CREATE 0x10000000U
#define IN_MASK_ADD 0x20000000U
#define IN_NONBLOCK 00004000
#define IN_CLOEXEC 02000000

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int inotify_init(void);
BIONIC_API int inotify_init1(int flags);
BIONIC_API int inotify_add_watch(int fd, const char* path, uint32_t mask);
BIONIC_API int inotify_rm_watch(int fd, int wd);
#ifdef __cplusplus
}
#endif
