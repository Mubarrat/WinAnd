#include "libc/stdlib.h"
#include "libc/wchar.h"

#include <new>
#include <string>

#include "libc/errno.h"

namespace {

template <typename Parse, typename... Options>
auto parse_ascii(const bionic_wchar_t* text, bionic_wchar_t** end, Parse parse, Options... options) {
    try {
        std::string input;
        for (auto* current = text; *current && static_cast<uint32_t>(*current) < 128; ++current)
            input.push_back(static_cast<char>(*current));
        char* stop = nullptr;
        const auto value = parse(input.c_str(), &stop, options...);
        if (end) *end = const_cast<bionic_wchar_t*>(text + (stop - input.c_str()));
        return value;
    } catch (const std::bad_alloc&) {
        errno = 12;
        if (end) *end = const_cast<bionic_wchar_t*>(text);
        return decltype(parse(nullptr, nullptr, options...)){0};
    }
}

} // namespace

double bionic_wcstod(const bionic_wchar_t* text, bionic_wchar_t** end) {
    return parse_ascii(text, end, bionic_strtod);
}

bionic_long_double bionic_wcstold(const bionic_wchar_t* text, bionic_wchar_t** end) {
    return parse_ascii(text, end, bionic_strtold);
}

float bionic_wcstof(const bionic_wchar_t* text, bionic_wchar_t** end) {
    return parse_ascii(text, end, bionic_strtof);
}

int64_t bionic_wcstol(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return parse_ascii(text, end, bionic_strtoll, base);
}

int64_t bionic_wcstoll(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return parse_ascii(text, end, bionic_strtoll, base);
}

uint64_t bionic_wcstoul(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return parse_ascii(text, end, bionic_strtoull, base);
}

uint64_t bionic_wcstoull(const bionic_wchar_t* text, bionic_wchar_t** end, int base) {
    return parse_ascii(text, end, bionic_strtoull, base);
}

