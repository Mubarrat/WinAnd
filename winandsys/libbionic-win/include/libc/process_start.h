#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (BIONIC_CALL *bionic_process_main)(int argc, char** argv, char** envp);

// WinAnd's isolated Android ELF process entry. raw_args points to the Linux
// initial stack layout: argc, argv[], NULL, envp[], NULL, auxv[].
BIONIC_API __attribute__((noreturn)) void __libc_init(
    void* raw_args, void* unused, bionic_process_main main_function,
    const void* structors);

#ifdef __cplusplus
}
#endif
