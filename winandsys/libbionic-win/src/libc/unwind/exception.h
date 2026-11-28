#pragma once

#include <stdint.h>
#include "export.h"

namespace bionic::unwind {

enum class Reason : int { foreign_exception_caught = 1 };

struct alignas(16) Exception {
    uint64_t exception_class;
    void (BIONIC_CALL *cleanup)(Reason, Exception*);
    uintptr_t private_1;
    uintptr_t private_2;
};

} // namespace bionic::unwind

extern "C" BIONIC_API void _Unwind_DeleteException(bionic::unwind::Exception* exception);
