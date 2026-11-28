#include "libc/stdlib.h"

#include <cerrno>
#include <cfenv>
#include <locale.h>
#include <mutex>

extern "C" BIONIC_API int* __errno();
extern "C" int __strtorQ(const char*, char**, int, void*);

namespace {

struct NumericLocale {
    _locale_t value = _create_locale(LC_NUMERIC, "C");
    ~NumericLocale() { if (value) _free_locale(value); }
};

template <typename Convert>
auto parse(const char* text, char** end, Convert convert) {
    const int previous = errno;
    static const NumericLocale locale;
    if (!locale.value) {
        if (end) *end = const_cast<char*>(text);
        errno = previous;
        *__errno() = 12;
        return decltype(convert(text, end, locale.value)){0};
    }

    errno = 0;
    const auto result = convert(text, end, locale.value);
    const int error = errno;
    errno = previous;
    if (error == ERANGE) *__errno() = 34;
    return result;
}

} // namespace

double bionic_strtod(const char* text, char** end) {
    return parse(text, end, _strtod_l);
}

extern "C" BIONIC_CALL double bionic_atof(const char* text) {
    return bionic_strtod(text, nullptr);
}

float bionic_strtof(const char* text, char** end) {
    return parse(text, end, _strtof_l);
}

double bionic_strtod_l(const char* text, char** end, bionic_locale_t) {
    return bionic_strtod(text, end);
}

float bionic_strtof_l(const char* text, char** end, bionic_locale_t) {
    return bionic_strtof(text, end);
}

bionic_long_double bionic_strtold(const char* text, char** end) {
    // The Android SysV ABI returns binary128 in XMM0, like a 128-bit vector.
    int rounding = 1;
    switch (std::fegetround()) {
        case FE_TOWARDZERO: rounding = 0; break;
        case FE_UPWARD: rounding = 2; break;
        case FE_DOWNWARD: rounding = 3; break;
    }
    static std::mutex parser_mutex;
    std::lock_guard lock(parser_mutex);
    const int previous = errno;
    errno = 0;
    bionic_long_double result{};
    __strtorQ(text, end, rounding, &result);
    const int error = errno;
    errno = previous;
    if (error == ERANGE) *__errno() = 34;
    return result;
}

bionic_long_double bionic_strtold_l(const char* text, char** end, bionic_locale_t) {
    return bionic_strtold(text, end);
}
