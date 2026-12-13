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
BIONIC_API int bionic_wait(int* status);
BIONIC_API int64_t bionic_wait3(int* status, int options, void* usage);
BIONIC_API int64_t bionic_wait4(int pid, int* status, int options, void* usage);
BIONIC_API int bionic_killpg(int group, int signal);
BIONIC_API int bionic_getsid(int pid);
#define WIFEXITED(status) (((status) & 0x7f) == 0)
#define WEXITSTATUS(status) (((status) >> 8) & 0xff)
#define WIFSIGNALED(status) (((status) & 0x7f) != 0 && ((status) & 0x7f) != 0x7f)
#define WTERMSIG(status) ((status) & 0x7f)
#define WIFSTOPPED(status) (((status) & 0xff) == 0x7f)
#define WSTOPSIG(status) (((status) >> 8) & 0xff)
#ifdef __cplusplus
}
#endif
