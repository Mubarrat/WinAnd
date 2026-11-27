#pragma once

#include <stddef.h>
#include <stdint.h>
#include "libc/signal.h"

enum {
    REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
    REG_RDI, REG_RSI, REG_RBP, REG_RBX, REG_RDX, REG_RAX, REG_RCX, REG_RSP,
    REG_RIP, REG_EFL, REG_CSGSFS, REG_ERR, REG_TRAPNO, REG_OLDMASK, REG_CR2, NGREG
};

struct bionic_stack {
    void* ss_sp;
    int ss_flags;
    size_t ss_size;
};

struct bionic_mcontext {
    int64_t gregs[NGREG];
    void* fpregs;
    uint64_t reserved[8];
};

typedef struct bionic_ucontext {
    uint64_t uc_flags;
    struct bionic_ucontext* uc_link;
    struct bionic_stack uc_stack;
    struct bionic_mcontext uc_mcontext;
    union {
        bionic_sigset_t uc_sigmask;
        bionic_sigset64_t uc_sigmask64;
    };
    uint64_t fpregs_storage[64];
} bionic_ucontext_t;
