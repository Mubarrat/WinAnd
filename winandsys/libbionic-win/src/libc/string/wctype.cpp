#include <Windows.h>

#include "libc/ctype.h"
#include "libc/wctype.h"

namespace {

struct UnicodeApi {
    using Property = int8_t (*)(int32_t, int);
    using Category = int8_t (*)(int32_t);
    using Transform = int32_t (*)(int32_t);

    HMODULE module = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Property property = reinterpret_cast<Property>(GetProcAddress(module, "u_hasBinaryProperty"));
    Category category = reinterpret_cast<Category>(GetProcAddress(module, "u_charType"));
    Transform lower = reinterpret_cast<Transform>(GetProcAddress(module, "u_tolower"));
    Transform upper = reinterpret_cast<Transform>(GetProcAddress(module, "u_toupper"));

    ~UnicodeApi() {
        if (module) FreeLibrary(module);
    }
};

const UnicodeApi& unicode() {
    static const UnicodeApi api;
    return api;
}

bool scalar(uint32_t ch) {
    return ch <= 0x10ffff && (ch < 0xd800 || ch > 0xdfff);
}

} // namespace

// Property IDs and general categories are part of the ICU C ABI.
int bionic_iswalnum(uint32_t ch) {
    if (ch < 128) return bionic_isalnum(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 44);
}

int bionic_iswalpha(uint32_t ch) {
    if (ch < 128) return bionic_isalpha(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 0);
}

int bionic_iswblank(uint32_t ch) {
    if (ch < 128) return bionic_isblank(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 45);
}

int bionic_iswgraph(uint32_t ch) {
    if (ch < 128) return bionic_isgraph(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 46);
}

int bionic_iswlower(uint32_t ch) {
    if (ch < 128) return bionic_islower(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 22);
}

int bionic_iswprint(uint32_t ch) {
    if (ch < 128) return bionic_isprint(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 47);
}

int bionic_iswspace(uint32_t ch) {
    if (ch < 128) return bionic_isspace(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 31);
}

int bionic_iswupper(uint32_t ch) {
    if (ch < 128) return bionic_isupper(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 30);
}

int bionic_iswxdigit(uint32_t ch) {
    if (ch < 128) return bionic_isxdigit(ch);
    return scalar(ch) && unicode().property && unicode().property(ch, 48);
}

int bionic_iswcntrl(uint32_t ch) {
    if (ch < 128) return bionic_iscntrl(ch);
    if (!scalar(ch) || !unicode().category) return 0;
    const auto category = unicode().category(ch);
    return category == 15;
}

int bionic_iswdigit(uint32_t ch) {
    if (ch < 128) return bionic_isdigit(ch);
    if (!scalar(ch) || !unicode().category) return 0;
    const auto category = unicode().category(ch);
    return category == 9;
}

int bionic_iswpunct(uint32_t ch) {
    if (ch < 128) return bionic_ispunct(ch);
    if (!scalar(ch) || !unicode().category) return 0;
    const auto category = unicode().category(ch);
    return category >= 19 && category <= 23;
}

uint32_t bionic_towlower(uint32_t ch) {
    if (ch < 128) return bionic_tolower(ch);
    return scalar(ch) && unicode().lower ? unicode().lower(ch) : ch;
}

uint32_t bionic_towupper(uint32_t ch) {
    if (ch < 128) return bionic_toupper(ch);
    return scalar(ch) && unicode().upper ? unicode().upper(ch) : ch;
}

int bionic_iswalnum_l(uint32_t ch, bionic_locale_t) { return bionic_iswalnum(ch); }
int bionic_iswalpha_l(uint32_t ch, bionic_locale_t) { return bionic_iswalpha(ch); }
int bionic_iswblank_l(uint32_t ch, bionic_locale_t) { return bionic_iswblank(ch); }
int bionic_iswgraph_l(uint32_t ch, bionic_locale_t) { return bionic_iswgraph(ch); }
int bionic_iswlower_l(uint32_t ch, bionic_locale_t) { return bionic_iswlower(ch); }
int bionic_iswprint_l(uint32_t ch, bionic_locale_t) { return bionic_iswprint(ch); }
int bionic_iswspace_l(uint32_t ch, bionic_locale_t) { return bionic_iswspace(ch); }
int bionic_iswupper_l(uint32_t ch, bionic_locale_t) { return bionic_iswupper(ch); }
int bionic_iswxdigit_l(uint32_t ch, bionic_locale_t) { return bionic_iswxdigit(ch); }
int bionic_iswcntrl_l(uint32_t ch, bionic_locale_t) { return bionic_iswcntrl(ch); }
int bionic_iswdigit_l(uint32_t ch, bionic_locale_t) { return bionic_iswdigit(ch); }
int bionic_iswpunct_l(uint32_t ch, bionic_locale_t) { return bionic_iswpunct(ch); }
uint32_t bionic_towlower_l(uint32_t ch, bionic_locale_t) { return bionic_towlower(ch); }
uint32_t bionic_towupper_l(uint32_t ch, bionic_locale_t) { return bionic_towupper(ch); }
