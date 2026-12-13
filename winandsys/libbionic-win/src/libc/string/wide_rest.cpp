#include "libc/errno.h"
#include "libc/malloc.h"
#include "libc/string.h"
#include "libc/time.h"
#include "libc/wchar.h"
#include "libc/wctype.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace {

int32_t lower_point(int32_t ch) {
    if (ch >= 'A' && ch <= 'Z') return ch + 32;
    return ch;
}

} // namespace

extern "C" BIONIC_CALL int32_t* bionic_wcsdup(const int32_t* text) {
    if (!text) return nullptr;
    const size_t length = bionic_wcslen(text);
    auto* copy = static_cast<int32_t*>(bionic_malloc((length + 1) * sizeof(int32_t)));
    if (!copy) return nullptr;
    std::memcpy(copy, text, (length + 1) * sizeof(int32_t));
    return copy;
}
extern "C" BIONIC_CALL size_t bionic_wcslcpy(int32_t* destination, const int32_t* source, size_t capacity) {
    const size_t length = bionic_wcslen(source);
    if (capacity) {
        const size_t copied = length < capacity ? length : capacity - 1;
        std::memcpy(destination, source, copied * sizeof(int32_t));
        destination[copied] = 0;
    }
    return length;
}
extern "C" BIONIC_CALL size_t bionic_wcslcat(int32_t* destination, const int32_t* source, size_t capacity) {
    const size_t dest_length = capacity ? bionic_wcsnlen(destination, capacity) : 0;
    if (dest_length >= capacity) return capacity + bionic_wcslen(source);
    return dest_length + bionic_wcslcpy(destination + dest_length, source, capacity - dest_length);
}
extern "C" BIONIC_CALL int32_t* bionic_wcsncat(int32_t* destination, const int32_t* source, size_t count) {
    int32_t* tail = destination + bionic_wcslen(destination);
    while (count > 0 && *source) {
        *tail++ = *source++;
        --count;
    }
    *tail = 0;
    return destination;
}
extern "C" BIONIC_CALL int32_t* bionic_wcspbrk(const int32_t* text, const int32_t* accepted) {
    if (!text || !accepted) return nullptr;
    for (const int32_t* cursor = text; *cursor; ++cursor)
        if (bionic_wcschr(accepted, *cursor)) return const_cast<int32_t*>(cursor);
    return nullptr;
}
extern "C" BIONIC_CALL size_t bionic_wcscspn(const int32_t* text, const int32_t* rejected) {
    size_t count = 0;
    while (text[count] && !bionic_wcschr(rejected, text[count])) ++count;
    return count;
}
extern "C" BIONIC_CALL size_t bionic_wcsspn(const int32_t* text, const int32_t* accepted) {
    size_t count = 0;
    while (text[count] && bionic_wcschr(accepted, text[count])) ++count;
    return count;
}
extern "C" BIONIC_CALL int32_t* bionic_wcstok(int32_t* text, const int32_t* delimiters, int32_t** cursor) {
    static thread_local int32_t* state = nullptr;
    int32_t* current = text ? text : (cursor ? *cursor : state);
    if (!current) return nullptr;
    while (*current && bionic_wcschr(delimiters, *current)) ++current;
    if (!*current) {
        if (cursor) *cursor = current;
        state = current;
        return nullptr;
    }
    int32_t* start = current;
    while (*current && !bionic_wcschr(delimiters, *current)) ++current;
    if (*current) {
        *current = 0;
        if (cursor) *cursor = current + 1;
        state = current + 1;
    } else {
        if (cursor) *cursor = current;
        state = current;
    }
    return start;
}
extern "C" BIONIC_CALL int32_t* bionic_wcswcs(const int32_t* haystack, const int32_t* needle) {
    if (!needle || !*needle) return const_cast<int32_t*>(haystack);
    for (const int32_t* cursor = haystack; *cursor; ++cursor) {
        size_t i = 0;
        while (needle[i] && cursor[i] == needle[i]) ++i;
        if (!needle[i]) return const_cast<int32_t*>(cursor);
    }
    return nullptr;
}
extern "C" BIONIC_CALL int bionic_wcscasecmp(const int32_t* left, const int32_t* right) {
    while (*left && *right) {
        const int32_t a = lower_point(*left);
        const int32_t b = lower_point(*right);
        if (a != b) return a < b ? -1 : 1;
        ++left; ++right;
    }
    if (*left) return 1;
    if (*right) return -1;
    return 0;
}
extern "C" BIONIC_CALL int bionic_wcsncasecmp(const int32_t* left, const int32_t* right, size_t count) {
    while (count > 0 && *left && *right) {
        const int32_t a = lower_point(*left);
        const int32_t b = lower_point(*right);
        if (a != b) return a < b ? -1 : 1;
        ++left; ++right; --count;
    }
    if (count == 0) return 0;
    if (*left) return 1;
    if (*right) return -1;
    return 0;
}
extern "C" BIONIC_CALL int bionic_wcscasecmp_l(const int32_t* left, const int32_t* right, bionic_locale_t) {
    return bionic_wcscasecmp(left, right);
}
extern "C" BIONIC_CALL int bionic_wcsncasecmp_l(const int32_t* left, const int32_t* right, size_t count, bionic_locale_t) {
    return bionic_wcsncasecmp(left, right, count);
}
extern "C" BIONIC_CALL void* bionic_wmempcpy(int32_t* destination, int32_t value, size_t count) {
    for (size_t i = 0; i < count; ++i) destination[i] = value;
    return destination + count;
}
extern "C" BIONIC_CALL size_t bionic_wcsftime(int32_t* output, size_t capacity, const int32_t* format,
                                                const bionic_tm* calendar) {
    // Convert wide format to narrow, reuse bionic_strftime, convert back.
    bionic_mbstate_t state{};
    const bionic_wchar_t* cursor = reinterpret_cast<const bionic_wchar_t*>(format);
    const size_t bytes = bionic_wcsrtombs(nullptr, &cursor, 0, &state);
    if (bytes == static_cast<size_t>(-1)) return 0;
    std::string pattern(bytes + 1, '\0');
    const bionic_wchar_t* again = reinterpret_cast<const bionic_wchar_t*>(format);
    bionic_mbstate_t reset{};
    if (bionic_wcsrtombs(pattern.data(), &again, pattern.size(), &reset) == static_cast<size_t>(-1)) return 0;
    char formatted[1024];
    const size_t written = bionic_strftime(formatted, sizeof(formatted), pattern.c_str(), calendar);
    if (!written || !output) return 0;
    bionic_mbstate_t decode_state{};
    const char* source = formatted;
    const bionic_wchar_t* sink = reinterpret_cast<bionic_wchar_t*>(output);
    const size_t decoded = bionic_mbsrtowcs(const_cast<bionic_wchar_t*>(sink), &source, capacity, &decode_state);
    return decoded == static_cast<size_t>(-1) ? 0 : decoded;
}
extern "C" BIONIC_CALL size_t bionic_wcsftime_l(int32_t* output, size_t capacity, const int32_t* format,
                                                 const bionic_tm* calendar, bionic_locale_t) {
    return bionic_wcsftime(output, capacity, format, calendar);
}
