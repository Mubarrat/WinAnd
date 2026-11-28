#include "libc/stdlib.h"

extern "C" BIONIC_CALL int64_t bionic_atol(const char* text) {
    return bionic_strtoll(text, nullptr, 10);
}

extern "C" BIONIC_CALL div_t bionic_div(int numerator, int denominator) {
    return {numerator / denominator, numerator % denominator};
}
#include "libc/errno.h"

namespace {

int digit(unsigned char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'Z') return ch - 'A' + 10;
    return 36;
}

bool space(char ch) {
    return ch == ' ' || (ch >= '\t' && ch <= '\r');
}

struct Parsed {
    uint64_t magnitude = 0;
    bool negative = false;
    bool overflow = false;
};

Parsed parse(const char* text, char** end, int base, bool signed_result) {
    if (end) *end = const_cast<char*>(text);
    if (base != 0 && (base < 2 || base > 36)) {
        errno = 22;
        return {};
    }
    const char* cursor = text;
    while (space(*cursor)) ++cursor;
    Parsed parsed;
    parsed.negative = *cursor == '-';
    if (*cursor == '-' || *cursor == '+') ++cursor;

    if ((base == 0 || base == 16) && cursor[0] == '0' &&
        (cursor[1] == 'x' || cursor[1] == 'X') && digit(cursor[2]) < 16) {
        base = 16;
        cursor += 2;
    } else if (base == 0) {
        base = *cursor == '0' ? 8 : 10;
    }

    const uint64_t maximum = signed_result ? uint64_t{INT64_MAX} + parsed.negative : UINT64_MAX;
    const auto cutoff = maximum / base;
    const auto remainder = maximum % base;
    const char* first = cursor;
    for (int value = digit(*cursor); value < base; value = digit(*++cursor)) {
        if (parsed.magnitude > cutoff ||
            (parsed.magnitude == cutoff && static_cast<uint64_t>(value) > remainder)) {
            parsed.overflow = true;
        } else if (!parsed.overflow) {
            parsed.magnitude = parsed.magnitude * base + value;
        }
    }
    if (end && cursor != first) *end = const_cast<char*>(cursor);
    if (parsed.overflow) errno = 34;
    return parsed;
}

} // namespace

int64_t bionic_strtoll(const char* text, char** end, int base) {
    const auto parsed = parse(text, end, base, true);
    if (parsed.overflow) return parsed.negative ? INT64_MIN : INT64_MAX;
    if (parsed.magnitude > uint64_t{INT64_MAX}) return INT64_MIN;
    const auto value = static_cast<int64_t>(parsed.magnitude);
    return parsed.negative ? -value : value;
}

uint64_t bionic_strtoull(const char* text, char** end, int base) {
    const auto parsed = parse(text, end, base, false);
    if (parsed.overflow) return UINT64_MAX;
    return parsed.negative ? uint64_t{0} - parsed.magnitude : parsed.magnitude;
}

extern "C" BIONIC_API int bionic_atoi(const char* text) {
    return static_cast<int>(bionic_strtoll(text, nullptr, 10));
}

int64_t bionic_strtoll_l(const char* text, char** end, int base, bionic_locale_t) {
    return bionic_strtoll(text, end, base);
}

uint64_t bionic_strtoull_l(const char* text, char** end, int base, bionic_locale_t) {
    return bionic_strtoull(text, end, base);
}
