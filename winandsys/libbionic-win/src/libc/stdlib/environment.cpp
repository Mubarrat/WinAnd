#define _CRT_SECURE_NO_WARNINGS
#include <cstdlib>
#include <cstring>

#include "libc/stdlib.h"

namespace {
char** process_environment() {
    return _environ;
}
}

extern "C" {
char** bionic_environ = process_environment();
}

char* bionic_getenv(const char* name) {
    if (!name || !*name || std::strchr(name, '=')) return nullptr;
    return std::getenv(name);
}

char* secure_getenv(const char* name) {
    // Windows launches the host with its final token and environment.
    return bionic_getenv(name);
}
