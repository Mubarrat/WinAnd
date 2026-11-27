#include "libc/string.h"
#include "libc/strings.h"
#include "libc/malloc.h"

namespace {

unsigned char lowercase_ascii(unsigned char byte) {
    return byte >= 'A' && byte <= 'Z' ? byte + ('a' - 'A') : byte;
}

} // namespace

int strncasecmp(const char* left, const char* right, size_t count) {
    while (count-- != 0) {
        const auto a = lowercase_ascii(*left++);
        const auto b = lowercase_ascii(*right++);
        if (a != b || a == 0) return a - b;
    }
    return 0;
}

int strcasecmp(const char* left, const char* right) {
    return strncasecmp(left, right, static_cast<size_t>(-1));
}

char* strcasestr(const char* haystack, const char* needle) {
    const size_t length = strlen(needle);
    if (!length) return const_cast<char*>(haystack);
    const auto first = lowercase_ascii(*needle);
    for (; *haystack; ++haystack) {
        if (lowercase_ascii(*haystack) == first && strncasecmp(haystack, needle, length) == 0)
            return const_cast<char*>(haystack);
    }
    return nullptr;
}

char* stpcpy(char* destination, const char* source) {
    const size_t length = strlen(source);
    memcpy(destination, source, length + 1);
    return destination + length;
}

void* bionic_memccpy(void* destination, const void* source, int stop, size_t count) {
    if (!count) return nullptr;
    const auto* end = static_cast<const unsigned char*>(memchr(source, stop, count));
    const size_t copied = end ? static_cast<size_t>(end - static_cast<const unsigned char*>(source)) + 1
                              : count;
    memcpy(destination, source, copied);
    return end ? static_cast<unsigned char*>(destination) + copied : nullptr;
}

char* strtok_r(char* text, const char* delimiters, char** cursor) {
    char* token = text ? text : *cursor;
    if (!token) return nullptr;
    token += strspn(token, delimiters);
    char* end = token + strcspn(token, delimiters);
    if (*end) {
        *end = '\0';
        *cursor = end + 1;
    } else {
        *cursor = end;
    }
    return token == end ? nullptr : token;
}

char* bionic_strtok(char* text, const char* delimiters) {
    static thread_local char* cursor;
    return strtok_r(text, delimiters, &cursor);
}

char* stpncpy(char* destination, const char* source, size_t count) {
    if (count == 0) return destination;
    const size_t length = strnlen(source, count);
    memcpy(destination, source, length);
    memset(destination + length, 0, count - length);
    return destination + length;
}

size_t strlcpy(char* destination, const char* source, size_t capacity) {
    const size_t length = strlen(source);
    if (capacity != 0) {
        const size_t copied = length < capacity ? length : capacity - 1;
        memcpy(destination, source, copied);
        destination[copied] = '\0';
    }
    return length;
}

size_t strlcat(char* destination, const char* source, size_t capacity) {
    const size_t length = capacity == 0 ? 0 : strnlen(destination, capacity);
    if (length == capacity) return capacity + strlen(source);
    return length + strlcpy(destination + length, source, capacity - length);
}

char* strsep(char** cursor, const char* delimiters) {
    char* token = *cursor;
    if (token == nullptr) return nullptr;
    char* end = token + strcspn(token, delimiters);
    if (*end == '\0') {
        *cursor = nullptr;
    } else {
        *end = '\0';
        *cursor = end + 1;
    }
    return token;
}

static char* duplicate_string(const char* source, size_t length) {
    auto* duplicate = static_cast<char*>(bionic_malloc(length + 1));
    if (!duplicate) return nullptr;
    memcpy(duplicate, source, length);
    duplicate[length] = '\0';
    return duplicate;
}

char* strndup(const char* source, size_t limit) {
    return duplicate_string(source, strnlen(source, limit));
}

char* bionic_strdup(const char* source) {
    return duplicate_string(source, strlen(source));
}

int bionic_strcoll(const char* left, const char* right) {
    return strcmp(left, right);
}

int bionic_strcoll_l(const char* left, const char* right, bionic_locale_t) {
    return bionic_strcoll(left, right);
}

size_t bionic_strxfrm(char* destination, const char* source, size_t capacity) {
    return strlcpy(destination, source, capacity);
}

size_t bionic_strxfrm_l(char* destination, const char* source, size_t capacity, bionic_locale_t) {
    return bionic_strxfrm(destination, source, capacity);
}
