#include <stddef.h>
#include <string.h>
#include "libc/string.h"

extern "C" {

BIONIC_API char* bionic_strcpy(char* destination, const char* source) {
    memcpy(destination, source, strlen(source) + 1);
    return destination;
}

BIONIC_API char* bionic_strcat(char* destination, const char* source) {
    bionic_strcpy(destination + strlen(destination), source);
    return destination;
}

BIONIC_API void* bionic_memset(void* destination, int value, size_t size) {
    return memset(destination, value, size);
}

BIONIC_API void* memset_explicit(void* destination, int value, size_t size) {
    auto* bytes = static_cast<volatile unsigned char*>(destination);
    for (size_t i = 0; i < size; ++i) bytes[i] = static_cast<unsigned char>(value);
    return destination;
}

BIONIC_API void* bionic_memmove(void* destination, const void* source, size_t size) {
    return memmove(destination, source, size);
}

BIONIC_API void* bionic_memcpy(void* destination, const void* source, size_t size) {
    return memcpy(destination, source, size);
}

BIONIC_API size_t bionic_strlen(const char* string) {
    return strlen(string);
}

BIONIC_API int bionic_strcmp(const char* left, const char* right) {
    return strcmp(left, right);
}

BIONIC_API int bionic_memcmp(const void* left, const void* right, size_t size) {
    return memcmp(left, right, size);
}

BIONIC_API void* bionic_memchr(const void* buffer, int value, size_t size) {
    return const_cast<void*>(memchr(buffer, value, size));
}

BIONIC_API char* bionic_strchr(const char* text, int value) {
    return const_cast<char*>(strchr(text, value));
}

BIONIC_API char* bionic_strrchr(const char* text, int value) {
    return const_cast<char*>(strrchr(text, value));
}

BIONIC_API int bionic_strncmp(const char* left, const char* right, size_t length) {
    return strncmp(left, right, length);
}

BIONIC_API char* bionic_strstr(const char* text, const char* needle) {
    return const_cast<char*>(strstr(text, needle));
}

BIONIC_API char* bionic_strncpy(char* destination, const char* source, size_t length) {
    if (!length) return destination;
    stpncpy(destination, source, length);
    return destination;
}

BIONIC_API size_t bionic_strnlen(const char* text, size_t limit) {
    return strnlen(text, limit);
}

BIONIC_API size_t bionic_strspn(const char* text, const char* accepted) {
    return strspn(text, accepted);
}

BIONIC_API size_t bionic_strcspn(const char* text, const char* rejected) {
    return strcspn(text, rejected);
}

BIONIC_API char* bionic_strpbrk(const char* text, const char* accepted) {
    return const_cast<char*>(strpbrk(text, accepted));
}

void* memrchr(const void* buffer, int value, size_t size) {
    const auto* bytes = static_cast<const unsigned char*>(buffer);
    const auto target = static_cast<unsigned char>(value);
    while (size) {
        if (bytes[--size] == target) return const_cast<unsigned char*>(bytes + size);
    }
    return nullptr;
}

char* strchrnul(const char* text, int value) {
    const auto target = static_cast<unsigned char>(value);
    while (*text && static_cast<unsigned char>(*text) != target) ++text;
    return const_cast<char*>(text);
}

}
