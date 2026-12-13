#pragma once

#include "export.h"
#include "libc/signal.h"

#define PIDFD_NONBLOCK 04000

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int pidfd_open(int pid, unsigned flags);
BIONIC_API int bionic_pidfd_getfd(int pidfd, int target_fd, unsigned flags);
BIONIC_API int bionic_pidfd_send_signal(int pidfd, int signal, bionic_siginfo_t* info, unsigned flags);
#ifdef __cplusplus
}
#endif
#define pidfd_getfd bionic_pidfd_getfd
#define pidfd_send_signal bionic_pidfd_send_signal
