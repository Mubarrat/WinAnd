#include "libc/wchar.h"

#include <algorithm>
#include <cstring>

size_t bionic_wcslen(const bionic_wchar_t* text) {
    const auto* end = text;
    while (*end) ++end;
    return static_cast<size_t>(end - text);
}

int bionic_wcscoll(const bionic_wchar_t* left, const bionic_wchar_t* right) {
    while (*left && *left == *right) {
        ++left;
        ++right;
    }
    return (*left > *right) - (*left < *right);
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
