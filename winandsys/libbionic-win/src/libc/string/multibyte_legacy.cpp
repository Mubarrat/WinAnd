#include "libc/string.h"
#include "libc/wchar.h"

#include <cstring>

#include "libc/errno.h"
#include "libc/malloc.h"

namespace {
// Minimal UTF-8 state shim: bionic_mbstate_t sequence[] holds partial bytes.
using State = bionic_mbstate_t;
State& state_of(void* state) {
    static thread_local State local{};
    return state ? *static_cast<State*>(state) : local;
}
} // namespace

char* bionic_basename_r(const char* path, char* buffer) {
    if (!path || !*path) return strlcpy(buffer, ".", 2) >= 2 ? buffer : buffer;
    const char* slash = std::strrchr(path, '/');
    const char* base = slash ? slash + 1 : path;
    if (!*base) base = "/";
    // _r variant has no capacity param in AOSP (PATH_MAX buffer).
    std::strcpy(buffer, base);
    return buffer;
}

char* bionic_dirname_r(const char* path, char* buffer) {
    if (!path || !*path) { std::strcpy(buffer, "."); return buffer; }
    const char* slash = std::strrchr(path, '/');
    if (!slash) { std::strcpy(buffer, "."); return buffer; }
    if (slash == path) { std::strcpy(buffer, "/"); return buffer; }
    std::strncpy(buffer, path, static_cast<size_t>(slash - path));
    buffer[slash - path] = '\0';
    // Trim trailing slashes (except root).
    size_t len = std::strlen(buffer);
    while (len > 1 && buffer[len - 1] == '/') buffer[--len] = '\0';
    if (len == 0) std::strcpy(buffer, ".");
    return buffer;
}

int bionic_mblen(const char* text, size_t size) {
    if (!text) return 0;
    bionic_mbstate_t state{};
    const size_t decoded = bionic_mbrlen(text, size, &state);
    if (decoded == static_cast<size_t>(-1)) return -1;
    if (decoded == static_cast<size_t>(-2)) { errno = 84; return -1; }
    return static_cast<int>(decoded);
}

int bionic_wctomb(char* output, uint32_t value) {
    bionic_mbstate_t state{};
    const size_t written = bionic_wcrtomb(output, static_cast<bionic_wchar_t>(value), &state);
    if (written == static_cast<size_t>(-1)) return -1;
    return static_cast<int>(written);
}

int64_t bionic_mbstowcs(bionic_wchar_t* output, const char* input, size_t count) {
    bionic_mbstate_t state{};
    const char* cursor = input;
    const size_t converted = bionic_mbsnrtowcs(output, &cursor, SIZE_MAX, count, &state);
    if (converted == static_cast<size_t>(-1)) return -1;
    return static_cast<int64_t>(converted);
}

int64_t bionic_wcstombs(char* output, const bionic_wchar_t* input, size_t count) {
    bionic_mbstate_t state{};
    const bionic_wchar_t* cursor = input;
    const size_t converted = bionic_wcsnrtombs(output, &cursor, SIZE_MAX, count, &state);
    if (converted == static_cast<size_t>(-1)) return -1;
    return static_cast<int64_t>(converted);
}

int bionic_wcwidth(uint32_t value) {
    if (value == 0) return -1;
    if (value < 0x20 || (value >= 0x7f && value < 0xa0)) return -1;
    // Wide ranges (East Asian Wide/Fullwidth) per common wcwidth tables,
    // reduced to the blocks Android apps most commonly hit.
    if ((value >= 0x1100 && value <= 0x115F) || value == 0x2329 || value == 0x232A ||
        (value >= 0x2E80 && value <= 0x303E) || (value >= 0x3041 && value <= 0x33FF) ||
        (value >= 0x3400 && value <= 0x4DBF) || (value >= 0x4E00 && value <= 0x9FFF) ||
        (value >= 0xA000 && value <= 0xA4CF) || (value >= 0xAC00 && value <= 0xD7A3) ||
        (value >= 0xF900 && value <= 0xFAFF) || (value >= 0xFE10 && value <= 0xFE19) ||
        (value >= 0xFE30 && value <= 0xFE6F) || (value >= 0xFF00 && value <= 0xFF60) ||
        (value >= 0xFFE0 && value <= 0xFFE6) || (value >= 0x20000 && value <= 0x2FFFD) ||
        (value >= 0x30000 && value <= 0x3FFFD)) return 2;
    return 1;
}

int bionic_wcswidth(const bionic_wchar_t* text, size_t count) {
    if (!text) return -1;
    int width = 0;
    for (size_t i = 0; i < count && text[i]; ++i) {
        const int w = bionic_wcwidth(static_cast<uint32_t>(text[i]));
        if (w < 0) return -1;
        width += w;
    }
    return width;
}

size_t bionic_mbrtoc16(uint16_t* output, const char* input, size_t size, void* state) {
    (void)state;
    bionic_mbstate_t mb{};
    bionic_wchar_t wc = 0;
    const size_t consumed = input ? bionic_mbrtowc(&wc, input, size, &mb) : static_cast<size_t>(-1);
    if (consumed == static_cast<size_t>(-1) || consumed == static_cast<size_t>(-2)) return consumed;
    if (!input) {
        if (output) *output = 0;
        return 0;
    }
    if (wc == 0) { if (output) *output = 0; return 0; }
    if (wc < 0x10000) { if (output) *output = static_cast<uint16_t>(wc); return consumed; }
    // Surrogate pair needs two calls; report first half and consume input.
    // The second half is delivered on the next call via thread-local stash.
    static thread_local uint16_t pending = 0;
    if (pending) {
        if (output) *output = pending;
        pending = 0;
        return 0;
    }
    const uint32_t v = static_cast<uint32_t>(wc) - 0x10000;
    if (output) *output = static_cast<uint16_t>(0xD800 + (v >> 10));
    pending = static_cast<uint16_t>(0xDC00 + (v & 0x3FF));
    return consumed;
}

size_t bionic_mbrtoc32(uint32_t* output, const char* input, size_t size, void* state) {
    (void)state;
    bionic_mbstate_t mb{};
    bionic_wchar_t wc = 0;
    const size_t consumed = input ? bionic_mbrtowc(&wc, input, size, &mb) : static_cast<size_t>(-1);
    if (consumed == static_cast<size_t>(-1) || consumed == static_cast<size_t>(-2)) return consumed;
    if (output) *output = static_cast<uint32_t>(wc);
    return consumed;
}

size_t bionic_c16rtomb(char* output, uint16_t value, void* state) {
    (void)state;
    bionic_mbstate_t mb{};
    static thread_local uint16_t high = 0;
    uint32_t wc = 0;
    if (high) {
        if (value < 0xDC00 || value > 0xDFFF) { errno = 84; high = 0; return static_cast<size_t>(-1); }
        wc = 0x10000u + ((static_cast<uint32_t>(high) - 0xD800u) << 10) + (value - 0xDC00u);
        high = 0;
    } else if (value >= 0xD800 && value <= 0xDBFF) {
        high = value;
        return static_cast<size_t>(-2);
    } else {
        wc = value;
    }
    if (!output) return bionic_wcrtomb(nullptr, static_cast<bionic_wchar_t>(wc), &mb);
    return bionic_wcrtomb(output, static_cast<bionic_wchar_t>(wc), &mb);
}

size_t bionic_c32rtomb(char* output, uint32_t value, void* state) {
    (void)state;
    bionic_mbstate_t mb{};
    return bionic_wcrtomb(output, static_cast<bionic_wchar_t>(value), &mb);
}
