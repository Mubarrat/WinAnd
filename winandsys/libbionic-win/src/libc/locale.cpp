#include "libc/langinfo.h"
#include "libc/malloc.h"

#include <atomic>
#include <climits>
#include <string_view>

#include "libc/errno.h"

struct bionic_locale {
    size_t mb_max;
};

namespace {

std::atomic<size_t> global_mb_max{4};
thread_local bionic_locale_t thread_locale = BIONIC_LC_GLOBAL_LOCALE;
char ascii_name[] = "C";
char utf8_name[] = "C.UTF-8";
char decimal_point[] = ".";
char empty[] = "";
bionic_lconv conventions{
    decimal_point, empty, empty, empty, empty, empty, empty, empty, empty, empty,
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX
};

size_t locale_width(std::string_view name) {
    if (name == "C" || name == "POSIX") return 1;
    if (name.empty() || name == "C.UTF-8" || name == "en_US.UTF-8") return 4;
    return 0;
}

size_t locale_width(bionic_locale_t locale) {
    return locale == BIONIC_LC_GLOBAL_LOCALE
        ? global_mb_max.load(std::memory_order_relaxed) : locale->mb_max;
}

bionic_locale_t allocate_locale(size_t width) {
    auto* locale = static_cast<bionic_locale_t>(bionic_malloc(sizeof(bionic_locale)));
    if (locale) locale->mb_max = width;
    return locale;
}

} // namespace

bionic_lconv* bionic_localeconv() {
    return &conventions;
}

bionic_locale_t duplocale(bionic_locale_t locale) {
    return allocate_locale(locale_width(locale));
}

void freelocale(bionic_locale_t locale) {
    bionic_free(locale);
}

bionic_locale_t newlocale(int mask, const char* name, bionic_locale_t) {
    if ((mask & ~BIONIC_LC_ALL_MASK) || !name) {
        errno = 22;
        return nullptr;
    }
    const auto width = locale_width(std::string_view(name));
    if (!width) {
        errno = 2;
        return nullptr;
    }
    return allocate_locale(width);
}

char* bionic_setlocale(int category, const char* name) {
    if (category < 0 || category > 12) {
        errno = 22;
        return nullptr;
    }
    auto width = global_mb_max.load(std::memory_order_relaxed);
    if (name) {
        width = locale_width(std::string_view(name));
        if (!width) {
            errno = 2;
            return nullptr;
        }
        global_mb_max.store(width, std::memory_order_relaxed);
    }
    return width == 4 ? utf8_name : ascii_name;
}

bionic_locale_t uselocale(bionic_locale_t locale) {
    const auto previous = thread_locale;
    if (locale) thread_locale = locale;
    return previous;
}

size_t __ctype_get_mb_cur_max() {
    return locale_width(thread_locale);
}

char* nl_langinfo(int item) {
    static char utf8[] = "UTF-8";
    static char ascii[] = "ANSI_X3.4-1968";
    if (item != BIONIC_CODESET) return empty;
    return __ctype_get_mb_cur_max() == 1 ? ascii : utf8;
}
