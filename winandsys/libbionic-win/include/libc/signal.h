#pragma once

#include <stdint.h>
#include <stddef.h>
#include "export.h"
#include "libc/time.h"

typedef uint64_t bionic_sigset_t;
typedef bionic_sigset_t bionic_sigset64_t;

union bionic_sigval {
    int sival_int;
    void* sival_ptr;
};

#define BIONIC_SIGSEGV 11
#define BIONIC_SIGTRAP 5
#define BIONIC_TRAP_BRKPT 1
#define BIONIC_SIG_BLOCK 0
#define BIONIC_SIG_UNBLOCK 1
#define BIONIC_SIG_SETMASK 2
#define BIONIC_SA_SIGINFO 4
#define BIONIC_SA_ONSTACK 0x08000000
#define BIONIC_SA_RESTART 0x10000000
#define BIONIC_SA_NODEFER 0x40000000
#define BIONIC_SA_RESETHAND 0x80000000u

typedef struct {
    int si_signo;
    int si_errno;
    int si_code;
    int padding;
    void* si_addr;
    uint64_t reserved[13];
} bionic_siginfo_t;

typedef struct bionic_stack {
    void* ss_sp;
    int ss_flags;
    size_t ss_size;
} bionic_stack_t;

#define BIONIC_SS_ONSTACK 1
#define BIONIC_SS_DISABLE 2
#define BIONIC_MINSIGSTKSZ 2048

struct bionic_sigaction {
    int sa_flags;
    union {
        void (BIONIC_CALL *sa_handler)(int);
        void (BIONIC_CALL *sa_sigaction)(int, bionic_siginfo_t*, void*);
    };
    bionic_sigset_t sa_mask;
    void (BIONIC_CALL *sa_restorer)(void);
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int sigemptyset(bionic_sigset_t* set);
BIONIC_API int sigemptyset64(bionic_sigset_t* set);
BIONIC_API int sigfillset(bionic_sigset_t* set);
BIONIC_API int sigfillset64(bionic_sigset_t* set);
BIONIC_API int sigaddset(bionic_sigset_t* set, int signal);
BIONIC_API int sigaddset64(bionic_sigset_t* set, int signal);
BIONIC_API int sigdelset(bionic_sigset_t* set, int signal);
BIONIC_API int sigdelset64(bionic_sigset_t* set, int signal);
BIONIC_API int sigismember(const bionic_sigset_t* set, int signal);
BIONIC_API int sigismember64(const bionic_sigset_t* set, int signal);
BIONIC_API int __libc_current_sigrtmin(void);
BIONIC_API int __libc_current_sigrtmax(void);
BIONIC_API int sigaction(int signal, const struct bionic_sigaction* action,
                         struct bionic_sigaction* old_action);
BIONIC_API int sigaction64(int signal, const struct bionic_sigaction* action,
                           struct bionic_sigaction* old_action);
BIONIC_API int pthread_sigmask(int how, const bionic_sigset_t* mask, bionic_sigset_t* old);
BIONIC_API int pthread_sigmask64(int how, const bionic_sigset64_t* mask, bionic_sigset64_t* old);
BIONIC_API int sigprocmask(int how, const bionic_sigset_t* mask, bionic_sigset_t* old);
BIONIC_API int sigprocmask64(int how, const bionic_sigset64_t* mask, bionic_sigset64_t* old);
BIONIC_API int bionic_raise(int signal);
BIONIC_API int sigqueue(int process, int signal, union bionic_sigval value);
typedef void (BIONIC_CALL *bionic_signal_handler)(int);
BIONIC_API bionic_signal_handler bionic_signal(int signal, bionic_signal_handler handler);
BIONIC_API int sigaltstack(const bionic_stack_t* stack, bionic_stack_t* previous);
BIONIC_API int sigwaitinfo(const bionic_sigset_t* mask, bionic_siginfo_t* info);
BIONIC_API int sigwaitinfo64(const bionic_sigset64_t* mask, bionic_siginfo_t* info);
BIONIC_API int tgkill(int process, int tid, int signal);
BIONIC_API int kill(int process, int signal);

BIONIC_API int bionic_sigpending(bionic_sigset_t* set);
BIONIC_API int bionic_sigpending64(bionic_sigset64_t* set);
BIONIC_API int bionic_sigsuspend(const bionic_sigset_t* mask);
BIONIC_API int bionic_sigsuspend64(const bionic_sigset64_t* mask);
BIONIC_API int bionic_sigwait(const bionic_sigset_t* mask, int* signal);
BIONIC_API int bionic_sigwait64(const bionic_sigset64_t* mask, int* signal);
BIONIC_API int bionic_sigtimedwait(const bionic_sigset_t* mask, bionic_siginfo_t* info, const struct bionic_timespec* timeout);
BIONIC_API int bionic_sigtimedwait64(const bionic_sigset64_t* mask, bionic_siginfo_t* info, const struct bionic_timespec* timeout);
BIONIC_API int bionic_sigblock(int mask);
BIONIC_API int bionic_sigsetmask(int mask);
BIONIC_API int bionic_sighold(int signal);
BIONIC_API int bionic_sigrelse(int signal);
BIONIC_API int bionic_sigpause(int mask);
BIONIC_API int bionic_siginterrupt(int signal, int flag);
BIONIC_API int bionic_sigignore(int signal);
BIONIC_API void bionic_psignal(int signal, const char* message);
BIONIC_API int bionic_psiginfo(const bionic_siginfo_t* info, const char* message);
BIONIC_API int bionic_tkill(int tid, int signal);
BIONIC_API int bionic_signalfd(int fd, const bionic_sigset_t* mask, int flags);
BIONIC_API int bionic_signalfd64(int fd, const bionic_sigset64_t* mask, int flags);
BIONIC_API bionic_signal_handler bionic_bsd_signal(int signal, bionic_signal_handler handler);
BIONIC_API bionic_signal_handler bionic_sysv_signal(int signal, bionic_signal_handler handler);
BIONIC_API bionic_signal_handler bionic_sigset_fn(int signal, bionic_signal_handler handler);

#ifdef __cplusplus
}
#endif
