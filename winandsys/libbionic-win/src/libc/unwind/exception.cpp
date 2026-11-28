#include "exception.h"
#include <stddef.h>

using bionic::unwind::Exception;
using bionic::unwind::Reason;

static_assert(sizeof(Exception) == 32 && alignof(Exception) == 16);
static_assert(offsetof(Exception, cleanup) == 8);

void _Unwind_DeleteException(Exception* exception) {
    if (exception->cleanup)
        exception->cleanup(Reason::foreign_exception_caught, exception);
}
