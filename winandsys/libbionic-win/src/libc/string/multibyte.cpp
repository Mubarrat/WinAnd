#include "libc/wchar.h"

#include <cstring>
#include "libc/errno.h"

namespace {

constexpr size_t illegal = static_cast<size_t>(-1);
constexpr size_t incomplete = static_cast<size_t>(-2);

size_t reject(bionic_mbstate_t& state, int error = 84) {
    state = {};
    errno = error;
    return illegal;
}

size_t decode(bionic_wchar_t* out, const char* input, size_t size, bionic_mbstate_t& state) {
    if (state.sequence[3]) return reject(state, 22);
    if (!input) {
        input = "";
        size = 1;
        out = nullptr;
    }
    if (!size) return incomplete;
    const auto ch = static_cast<unsigned char>(*input);
    if (!state.sequence[0] && ch < 0x80) {
        if (out) *out = ch;
        return ch ? 1 : 0;
    }

    size_t stored = 0;
    while (stored < 3 && state.sequence[stored]) ++stored;
    const auto first = stored ? state.sequence[0] : ch;
    const size_t length = first >= 0xc2 && first <= 0xdf ? 2 :
        first >= 0xe0 && first <= 0xef ? 3 : first >= 0xf0 && first <= 0xf4 ? 4 : 0;
    if (!length || stored >= length) return reject(state);
    size_t consumed = 0;
    while (stored < length && consumed < size) {
        const auto byte = static_cast<unsigned char>(input[consumed++]);
        if (stored && ((byte & 0xc0) != 0x80 ||
            (stored == 1 && ((first == 0xe0 && byte < 0xa0) || (first == 0xed && byte >= 0xa0) ||
                             (first == 0xf0 && byte < 0x90) || (first == 0xf4 && byte >= 0x90)))))
            return reject(state);
        state.sequence[stored++] = byte;
    }
    if (stored < length) return incomplete;
    uint32_t value = first & (0x7fu >> length);
    for (size_t index = 1; index < length; ++index)
        value = (value << 6) | (state.sequence[index] & 0x3f);
    state = {};
    if (out) *out = static_cast<bionic_wchar_t>(value);
    return consumed;
}

size_t encode(char* out, bionic_wchar_t ch, bionic_mbstate_t& state) {
    if (state.sequence[0]) return reject(state);
    if (!out) return 1;
    const auto value = static_cast<uint32_t>(ch);
    if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return reject(state);
    if (value < 0x80) {
        *out = static_cast<char>(value);
        return 1;
    }
    const size_t length = value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;
    auto remainder = value;
    for (size_t index = length - 1; index > 0; --index) {
        out[index] = static_cast<char>(0x80 | (remainder & 0x3f));
        remainder >>= 6;
    }
    constexpr unsigned prefixes[]{0, 0, 0xc0, 0xe0, 0xf0};
    out[0] = static_cast<char>(prefixes[length] | remainder);
    return length;
}

} // namespace

int bionic_mbsinit(const bionic_mbstate_t* state) {
    return !state || !state->sequence[0];
}

size_t bionic_mbrtowc(bionic_wchar_t* out, const char* input, size_t size, bionic_mbstate_t* state) {
    static thread_local bionic_mbstate_t local{};
    return decode(out, input, size, state ? *state : local);
}

size_t bionic_mbrlen(const char* input, size_t size, bionic_mbstate_t* state) {
    static thread_local bionic_mbstate_t local{};
    return decode(nullptr, input, size, state ? *state : local);
}

int bionic_mbtowc(bionic_wchar_t* out, const char* input, size_t size) {
    if (!input) return 0;
    bionic_mbstate_t state{};
    const size_t converted = decode(out, input, size, state);
    if (converted == incomplete) errno = 84;
    return converted == incomplete || converted == illegal ? -1 : static_cast<int>(converted);
}

size_t bionic_wcrtomb(char* out, bionic_wchar_t value, bionic_mbstate_t* state) {
    static thread_local bionic_mbstate_t local{};
    return encode(out, value, state ? *state : local);
}

uint32_t bionic_btowc(int ch) {
    return static_cast<unsigned>(ch) < 128 ? static_cast<uint32_t>(ch) : UINT32_MAX;
}

int bionic_wctob(uint32_t ch) {
    return ch < 128 ? static_cast<int>(ch) : -1;
}

size_t bionic_mbsnrtowcs(bionic_wchar_t* out, const char** input, size_t bytes,
                         size_t count, bionic_mbstate_t* state) {
    static thread_local bionic_mbstate_t local{};
    auto& current = state ? *state : local;
    const char* cursor = *input;
    size_t converted = 0;
    while (bytes && (!out || converted < count)) {
        const auto size = decode(out ? out + converted : nullptr, cursor, bytes, current);
        if (size == illegal || size == incomplete) {
            if (out) *input = size == incomplete ? cursor + bytes : cursor;
            return reject(current);
        }
        if (!size) {
            if (out) *input = nullptr;
            return converted;
        }
        cursor += size;
        bytes -= size;
        ++converted;
    }
    if (out) *input = cursor;
    return converted;
}

size_t bionic_mbsrtowcs(bionic_wchar_t* out, const char** input, size_t count, bionic_mbstate_t* state) {
    return bionic_mbsnrtowcs(out, input, SIZE_MAX, count, state);
}

size_t bionic_wcsnrtombs(char* out, const bionic_wchar_t** input, size_t count,
                         size_t bytes, bionic_mbstate_t* state) {
    static thread_local bionic_mbstate_t local{};
    auto& current = state ? *state : local;
    if (current.sequence[0]) return reject(current);
    const auto* cursor = *input;
    size_t written = 0;
    while (count && (!out || written < bytes)) {
        char buffer[4];
        const auto size = encode(buffer, *cursor, current);
        if (size == illegal) {
            if (out) *input = cursor;
            return illegal;
        }
        if (out) {
            if (size > bytes - written) break;
            std::memcpy(out + written, buffer, size);
        }
        if (!*cursor) {
            if (out) *input = nullptr;
            return written;
        }
        written += size;
        ++cursor;
        --count;
    }
    if (out) *input = cursor;
    return written;
}

size_t bionic_wcsrtombs(char* out, const bionic_wchar_t** input, size_t bytes, bionic_mbstate_t* state) {
    return bionic_wcsnrtombs(out, input, SIZE_MAX, bytes, state);
}
