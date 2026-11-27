#include "libc/stdlib.h"

#include <cerrno>
#include <locale.h>

extern "C" BIONIC_API int* __errno();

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

float bionic_strtof(const char* text, char** end) {
    return parse(text, end, _strtof_l);
}

double bionic_strtod_l(const char* text, char** end, bionic_locale_t) {
    return bionic_strtod(text, end);
}

float bionic_strtof_l(const char* text, char** end, bionic_locale_t) {
    return bionic_strtof(text, end);
}
