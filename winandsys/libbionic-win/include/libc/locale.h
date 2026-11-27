#pragma once

#include <stddef.h>
#include "export.h"

// Host-facing names avoid colliding with UCRT declarations.
typedef struct bionic_locale* bionic_locale_t;
#define BIONIC_LC_GLOBAL_LOCALE ((bionic_locale_t)-1)
#define BIONIC_LC_ALL_MASK 0x1fbf

struct bionic_lconv {
    char* decimal_point;
    char* thousands_sep;
    char* grouping;
    char* int_curr_symbol;
    char* currency_symbol;
    char* mon_decimal_point;
    char* mon_thousands_sep;
    char* mon_grouping;
    char* positive_sign;
    char* negative_sign;
    char int_frac_digits;
    char frac_digits;
    char p_cs_precedes;
    char p_sep_by_space;
    char n_cs_precedes;
    char n_sep_by_space;
    char p_sign_posn;
    char n_sign_posn;
    char int_p_cs_precedes;
    char int_p_sep_by_space;
    char int_n_cs_precedes;
    char int_n_sep_by_space;
    char int_p_sign_posn;
    char int_n_sign_posn;
};

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API struct bionic_lconv* bionic_localeconv(void);
BIONIC_API bionic_locale_t duplocale(bionic_locale_t locale);
BIONIC_API void freelocale(bionic_locale_t locale);
BIONIC_API bionic_locale_t newlocale(int mask, const char* name, bionic_locale_t base);
BIONIC_API char* bionic_setlocale(int category, const char* name);
BIONIC_API bionic_locale_t uselocale(bionic_locale_t locale);
BIONIC_API size_t __ctype_get_mb_cur_max(void);

#ifdef __cplusplus
}
#endif
