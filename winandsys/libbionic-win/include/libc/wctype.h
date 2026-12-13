#pragma once

#include <stdint.h>
#include "libc/locale.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int bionic_iswalnum(uint32_t ch);
BIONIC_API int bionic_iswalnum_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswalpha(uint32_t ch);
BIONIC_API int bionic_iswalpha_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswblank(uint32_t ch);
BIONIC_API int bionic_iswblank_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswgraph(uint32_t ch);
BIONIC_API int bionic_iswgraph_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswlower(uint32_t ch);
BIONIC_API int bionic_iswlower_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswprint(uint32_t ch);
BIONIC_API int bionic_iswprint_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswspace(uint32_t ch);
BIONIC_API int bionic_iswspace_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswupper(uint32_t ch);
BIONIC_API int bionic_iswupper_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswxdigit(uint32_t ch);
BIONIC_API int bionic_iswxdigit_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswcntrl(uint32_t ch);
BIONIC_API int bionic_iswcntrl_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswdigit(uint32_t ch);
BIONIC_API int bionic_iswdigit_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API int bionic_iswpunct(uint32_t ch);
BIONIC_API int bionic_iswpunct_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API uint32_t bionic_wctype(const char* property);
BIONIC_API uint32_t bionic_wctype_l2(const char* property, bionic_locale_t locale);
BIONIC_API uint32_t bionic_wctrans(const char* property);
BIONIC_API uint32_t bionic_towctrans(uint32_t wc, uint32_t description);
BIONIC_API int bionic_iswctype(uint32_t wc, uint32_t type);
BIONIC_API int bionic_iswctype_l(uint32_t wc, uint32_t type, bionic_locale_t locale);
BIONIC_API uint32_t bionic_towlower(uint32_t ch);
BIONIC_API uint32_t bionic_towlower_l(uint32_t ch, bionic_locale_t locale);
BIONIC_API uint32_t bionic_towupper(uint32_t ch);
BIONIC_API uint32_t bionic_towupper_l(uint32_t ch, bionic_locale_t locale);

#ifdef __cplusplus
}
#endif
