#pragma once

#include <stdint.h>
#include "export.h"

// Internal entry point for translated x86-64 Linux syscall instructions.
extern "C" BIONIC_API int64_t winand_guest_raw_syscall(
    int64_t number, uintptr_t a, uintptr_t b, uintptr_t c,
    uintptr_t d, uintptr_t e, uintptr_t f);
