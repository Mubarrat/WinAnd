#include <WinSock2.h>
#include <WS2tcpip.h>
#include <cstdint>
#include <cstring>

#include "libc/ctype.h"
#include "libc/errno.h"

// Loopback IPv6 address (::1) as a public data object.
extern "C" const IN6_ADDR bionic_in6addr_loopback = [] {
    IN6_ADDR value{};
    value.u.Byte[15] = 1;
    return value;
}();

// Global __dso_handle anchor (address identity matters, value does not).
extern "C" BIONIC_API void* bionic_dso_handle = nullptr;
extern "C" BIONIC_API void* __dso_handle_anchor = nullptr;

// glibc-style malloc hooks: always null (no interposition; WinAnd allocator
// is the authority). Declared as data so fortified guests link.
extern "C" BIONIC_API void* bionic___malloc_hook = nullptr;
extern "C" BIONIC_API void* bionic___realloc_hook = nullptr;
extern "C" BIONIC_API void* bionic___memalign_hook = nullptr;
extern "C" BIONIC_API void* bionic___free_hook = nullptr;

namespace {

// The _ctype_ table is already exported from ctype.cpp; provide the
// lowercase/uppercase translation tables referenced by legacy guests.
struct CharTables {
    unsigned char lower[256];
    unsigned char upper[256];
    CharTables() {
        for (int i = 0; i < 256; ++i) {
            const unsigned char ch = static_cast<unsigned char>(i);
            lower[i] = (ch >= 'A' && ch <= 'Z') ? static_cast<unsigned char>(ch + 32) : ch;
            upper[i] = (ch >= 'a' && ch <= 'z') ? static_cast<unsigned char>(ch - 32) : ch;
        }
    }
};

const CharTables& tables() {
    static const CharTables value;
    return value;
}

} // namespace

extern "C" BIONIC_API const unsigned char* bionic__tolower_tab = tables().lower;
extern "C" BIONIC_API const unsigned char* bionic__toupper_tab = tables().upper;

// Page size/shift data objects (guests read these directly).
extern "C" BIONIC_API int bionic___page_size = 4096;
extern "C" BIONIC_API int bionic___page_shift = 12;

// __progname points at the current program name buffer.
extern "C" BIONIC_API char* bionic___progname = nullptr;

// __isthreaded flag object.
extern "C" BIONIC_API int bionic___isthreaded = 1;

// __popcount_tab for legacy __popcountsi2 helper.
extern "C" BIONIC_API const unsigned char bionic___popcount_tab[256] = {
    0,1,1,2,1,2,2,3,1,2,2,3,2,3,3,4,1,2,2,3,2,3,3,4,2,3,3,4,3,4,4,5,
    1,2,2,3,2,3,3,4,2,3,3,4,3,4,4,5,2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,
    1,2,2,3,2,3,3,4,2,3,3,4,3,4,4,5,2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,
    2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,3,4,4,5,4,5,5,6,4,5,5,6,5,6,6,7,
    1,2,2,3,2,3,3,4,2,3,3,4,3,4,4,5,2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,
    2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,3,4,4,5,4,5,5,6,4,5,5,6,5,6,6,7,
    2,3,3,4,3,4,4,5,3,4,4,5,4,5,5,6,3,4,4,5,4,5,5,6,4,5,5,6,5,6,6,7,
    3,4,4,5,4,5,5,6,4,5,5,6,5,6,6,7,4,5,5,6,5,6,6,7,5,6,6,7,6,7,7,8,
};
