#include "libc/string.h"
#include "libc/malloc.h"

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
