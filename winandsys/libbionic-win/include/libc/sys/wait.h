#pragma once

#include "libc/signal.h"

#define P_ALL 0
#define P_PID 1
#define P_PGID 2
#define P_PIDFD 3
#define WNOHANG 1
#define WSTOPPED 2
#define WEXITED 4
#define WCONTINUED 8
#define WNOWAIT 0x01000000

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int waitid(int type, unsigned id, bionic_siginfo_t* info, int options);
BIONIC_API int waitpid(int pid, int* status, int options);
#ifdef __cplusplus
}
#endif
