#define _CRT_SECURE_NO_WARNINGS
#include <cstdlib>
#include <cstring>

#include "libc/stdlib.h"

char* bionic_getenv(const char* name) {
    if (!name || !*name || std::strchr(name, '=')) return nullptr;
    return std::getenv(name);
}
