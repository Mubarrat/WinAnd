#include <cstdio>

#include "libc/string.h"

namespace {

struct Error {
    const char* name;
    const char* description;
};

constexpr Error lookup(int number) {
    switch (number) {
#define __BIONIC_ERRDEF(number, name, description) case number: return {name, description};
#include "errdefs.inc"
    default: return {};
    }
}

} // namespace

const char* strerrorname_np(int number) {
    return lookup(number).name;
}

int strerror_r(int number, char* buffer, size_t capacity) {
    if (capacity == 0) return 34;
    if (!buffer) return 22;
    if (const auto* description = lookup(number).description) {
        return strlcpy(buffer, description, capacity) >= capacity ? 34 : 0;
    }
    const int length = std::snprintf(buffer, capacity, "Unknown error %d", number);
    return length < 0 || static_cast<size_t>(length) >= capacity ? 34 : 0;
}

char* bionic_strerror(int number) {
    if (const auto* description = lookup(number).description) return const_cast<char*>(description);
    thread_local char buffer[64];
    strerror_r(number, buffer, sizeof(buffer));
    return buffer;
}

extern "C" {

BIONIC_API char* __gnu_strerror_r(int number, char* buffer, size_t capacity) {
    strerror_r(number, buffer, capacity);
    return buffer;
}

BIONIC_API char* strerror_l(int number, void*) {
    return bionic_strerror(number);
}

}
