#include "export.h"

using AtForkHandler = void (BIONIC_CALL *)();

// WinAnd has no process cloning operation that invokes these callbacks.
extern "C" BIONIC_API int __register_atfork(AtForkHandler, AtForkHandler, AtForkHandler, void*) {
    return 0;
}
