#pragma once
/* WinAnd pty surface: no PTY backend; declarations for link compatibility. */
#include <termios.h>
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int bionic_openpty(int* amaster, int* aslave, char* name, const void* termp, const void* winp);
BIONIC_API int bionic_forkpty(int* amaster, char* name, const void* termp, const void* winp);
BIONIC_API int bionic_login_tty(int fd);
BIONIC_API char* bionic_ptsname(int fd);
BIONIC_API int bionic_ptsname_r(int fd, char* buffer, size_t buflen);
BIONIC_API char* bionic_ttyname(int fd);
BIONIC_API int bionic_ttyname_r(int fd, char* buffer, size_t buflen);
BIONIC_API int bionic_grantpt(int fd);
BIONIC_API int bionic_unlockpt(int fd);
#ifdef __cplusplus
}
#endif
