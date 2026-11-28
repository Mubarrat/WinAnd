#include "libc/sys/prctl.h"
#include "libc/pthread.h"
#include "libc/vfs/mapping.h"

#include <cstring>
#include "libc/errno.h"

// Fixed-signature SysV entry shares the integer register layout of guest prctl.
extern "C" BIONIC_CALL int bionic_prctl(int option, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    int error = 22;
    switch (option) {
    case PR_SET_NAME:
        if (!a) { error = 14; break; }
        {
            char name[16]{};
            const auto* input = reinterpret_cast<const char*>(a);
            std::memcpy(name, input, strnlen(input, sizeof(name) - 1));
            error = pthread_setname_np(pthread_self(), name);
        }
        break;
    case PR_GET_NAME:
        if (!a) { error = 14; break; }
        {
            char name[16]{};
            error = pthread_getname_np(pthread_self(), name, sizeof(name));
            if (!error) std::memcpy(reinterpret_cast<void*>(a), name, sizeof(name));
        }
        break;
    case PR_SET_VMA:
        if (a == PR_SET_VMA_ANON_NAME)
            return bionic::vfs::name_anonymous_mapping(b, c, reinterpret_cast<const char*>(d));
        break;
    }
    if (!error) return 0;
    errno = error;
    return -1;
}
