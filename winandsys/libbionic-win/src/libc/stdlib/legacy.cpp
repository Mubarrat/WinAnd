#include "libc/stdlib.h"

#include <cstdint>
#include <cstring>
#include <new>
#include <string>

#include "libc/errno.h"

extern "C" BIONIC_CALL int bionic_abs(int value) {
    // INT_MIN negation overflows in C; AOSP returns INT_MIN unchanged.
    return value == INT32_MIN ? INT32_MIN : (value < 0 ? -value : value);
}

extern "C" BIONIC_CALL int64_t bionic_labs(int64_t value) {
    return value == INT64_MIN ? INT64_MIN : (value < 0 ? -value : value);
}

extern "C" BIONIC_CALL int64_t bionic_llabs(int64_t value) {
    return bionic_labs(value);
}

extern "C" BIONIC_CALL int64_t bionic_imaxabs(int64_t value) {
    return bionic_labs(value);
}

extern "C" BIONIC_CALL int64_t bionic_atoll(const char* text) {
    return bionic_strtoll(text, nullptr, 10);
}

extern "C" BIONIC_CALL int64_t bionic_strntoimax(const char* text, char** end, int base, size_t count) {
    // AOSP semantics: parse at most count chars; implement by bounded copy.
    if (!text) { errno = 14; return 0; }
    std::string bounded(text, count);
    return bionic_strtoll(bounded.c_str(), end ? &*end : nullptr, base);
}

extern "C" BIONIC_CALL uint64_t bionic_strntoumax(const char* text, char** end, int base, size_t count) {
    if (!text) { errno = 14; return 0; }
    std::string bounded(text, count);
    return bionic_strtoull(bounded.c_str(), end ? &*end : nullptr, base);
}

extern "C" BIONIC_CALL void* bionic_valloc(size_t size) {
    // Page-aligned allocation. Round the request up to a page multiple as
    // _aligned_malloc requires the size to be a multiple of the alignment.
    constexpr size_t page = 4096;
    const size_t rounded = (size + page - 1) & ~(page - 1);
    return bionic_aligned_alloc(page, rounded == 0 ? page : rounded);
}

extern "C" BIONIC_CALL void* bionic_pvalloc(size_t size) {
    const size_t page = 4096;
    const size_t rounded = (size + page - 1) & ~(page - 1);
    return bionic_aligned_alloc(page, rounded == 0 ? page : rounded);
}

extern "C" BIONIC_CALL char* bionic_mktemp(char* pattern) {
    if (!pattern) return nullptr;
    const size_t length = std::strlen(pattern);
    if (length < 6 || std::strcmp(pattern + length - 6, "XXXXXX") != 0) return nullptr;
    // Insecure legacy API: generate a name without creating the file.
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    char* suffix = pattern + length - 6;
    for (int i = 0; i < 6; ++i) suffix[i] = alphabet[arc4random_uniform(sizeof(alphabet) - 1)];
    return pattern;
}
