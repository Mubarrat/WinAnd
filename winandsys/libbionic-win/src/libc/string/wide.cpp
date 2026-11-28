#include "libc/wchar.h"

#include <algorithm>
#include <cstring>

size_t bionic_wcslen(const bionic_wchar_t* text) {
    const auto* end = text;
    while (*end) ++end;
    return static_cast<size_t>(end - text);
}

int bionic_wcscoll(const bionic_wchar_t* left, const bionic_wchar_t* right) {
    return bionic_wcscmp(left, right);
}

int bionic_wcscmp(const bionic_wchar_t* left, const bionic_wchar_t* right) {
    while (*left && *left == *right) {
        ++left;
        ++right;
    }
    return (*left > *right) - (*left < *right);
}

size_t bionic_wcsnlen(const bionic_wchar_t* text, size_t count) {
    size_t length = 0;
    while (length < count && text[length]) ++length;
    return length;
}

int bionic_wcsncmp(const bionic_wchar_t* left, const bionic_wchar_t* right, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        if (left[index] != right[index]) return left[index] < right[index] ? -1 : 1;
        if (!left[index]) break;
    }
    return 0;
}

bionic_wchar_t* bionic_wcpcpy(bionic_wchar_t* out, const bionic_wchar_t* text) {
    const auto count = bionic_wcslen(text);
    bionic_wmemcpy(out, text, count + 1);
    return out + count;
}

bionic_wchar_t* bionic_wcscpy(bionic_wchar_t* out, const bionic_wchar_t* text) {
    bionic_wcpcpy(out, text);
    return out;
}

bionic_wchar_t* bionic_wcpncpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count) {
    const auto copied = bionic_wcsnlen(text, count);
    bionic_wmemcpy(out, text, copied);
    if (copied < count) bionic_wmemset(out + copied, 0, count - copied);
    return out + copied;
}

bionic_wchar_t* bionic_wcsncpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count) {
    bionic_wcpncpy(out, text, count);
    return out;
}

bionic_wchar_t* bionic_wcschr(const bionic_wchar_t* text, bionic_wchar_t ch) {
    for (;;) {
        if (*text == ch) return const_cast<bionic_wchar_t*>(text);
        if (!*text++) return nullptr;
    }
}

bionic_wchar_t* bionic_wcsrchr(const bionic_wchar_t* text, bionic_wchar_t ch) {
    const bionic_wchar_t* last = nullptr;
    do {
        if (*text == ch) last = text;
    } while (*text++);
    return const_cast<bionic_wchar_t*>(last);
}

bionic_wchar_t* bionic_wcsstr(const bionic_wchar_t* text, const bionic_wchar_t* needle) {
    const auto length = bionic_wcslen(needle);
    if (!length) return const_cast<bionic_wchar_t*>(text);
    for (; *text; ++text)
        if (*text == *needle && bionic_wcsncmp(text, needle, length) == 0)
            return const_cast<bionic_wchar_t*>(text);
    return nullptr;
}

bionic_wchar_t* bionic_wmemcpy(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count) {
    if (count) std::memcpy(out, text, count * sizeof(*out));
    return out;
}

bionic_wchar_t* bionic_wmemmove(bionic_wchar_t* out, const bionic_wchar_t* text, size_t count) {
    if (count) std::memmove(out, text, count * sizeof(*out));
    return out;
}

bionic_wchar_t* bionic_wmemset(bionic_wchar_t* out, bionic_wchar_t ch, size_t count) {
    for (size_t index = 0; index < count; ++index) out[index] = ch;
    return out;
}

int bionic_wcscoll_l(const bionic_wchar_t* left, const bionic_wchar_t* right, bionic_locale_t) {
    return bionic_wcscoll(left, right);
}

size_t bionic_wcsxfrm(bionic_wchar_t* out, const bionic_wchar_t* input, size_t count) {
    const size_t length = bionic_wcslen(input);
    if (count) {
        const size_t copied = (std::min)(length, count - 1);
        std::memcpy(out, input, copied * sizeof(*input));
        out[copied] = 0;
    }
    return length;
}

size_t bionic_wcsxfrm_l(bionic_wchar_t* out, const bionic_wchar_t* input,
                        size_t count, bionic_locale_t) {
    return bionic_wcsxfrm(out, input, count);
}

bionic_wchar_t* bionic_wmemchr(const bionic_wchar_t* data, bionic_wchar_t value, size_t count) {
    for (size_t index = 0; index < count; ++index)
        if (data[index] == value) return const_cast<bionic_wchar_t*>(data + index);
    return nullptr;
}

int bionic_wmemcmp(const bionic_wchar_t* left, const bionic_wchar_t* right, size_t count) {
    for (size_t index = 0; index < count; ++index)
        if (left[index] != right[index]) return left[index] < right[index] ? -1 : 1;
    return 0;
}
