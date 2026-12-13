#include "libc/string.h"
#include "libc/strings.h"

#include <cstdint>
#include <cstring>

namespace {
unsigned char lower_ascii(unsigned char byte) {
    return byte >= 'A' && byte <= 'Z' ? static_cast<unsigned char>(byte + ('a' - 'A')) : byte;
}
} // namespace

char* bionic_strncat(char* destination, const char* source, size_t count) {
    char* tail = destination + strlen(destination);
    while (count > 0 && *source) {
        *tail++ = *source++;
        --count;
    }
    *tail = '\0';
    return destination;
}

void* bionic_mempcpy(void* destination, const void* source, size_t size) {
    memcpy(destination, source, size);
    return static_cast<unsigned char*>(destination) + size;
}

void bionic_bcopy(const void* source, void* destination, size_t size) {
    memmove(destination, source, size);
}

void bionic_bzero_void(void* destination, size_t size) {
    memset(destination, 0, size);
}

int bionic_strcasecmp_l(const char* left, const char* right, bionic_locale_t) {
    return strcasecmp(left, right);
}

int bionic_strncasecmp_l(const char* left, const char* right, size_t count, bionic_locale_t) {
    return strncasecmp(left, right, count);
}

char* bionic_index(const char* text, int value) {
    return const_cast<char*>(std::strchr(text, value));
}

char* bionic_rindex(const char* text, int value) {
    return const_cast<char*>(std::strrchr(text, value));
}
