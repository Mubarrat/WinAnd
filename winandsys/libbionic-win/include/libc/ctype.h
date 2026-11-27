#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int bionic_isalnum(int ch);
BIONIC_API int bionic_isalpha(int ch);
BIONIC_API int bionic_isblank(int ch);
BIONIC_API int bionic_iscntrl(int ch);
BIONIC_API int bionic_isdigit(int ch);
BIONIC_API int bionic_isgraph(int ch);
BIONIC_API int bionic_islower(int ch);
BIONIC_API int bionic_isprint(int ch);
BIONIC_API int bionic_ispunct(int ch);
BIONIC_API int bionic_isspace(int ch);
BIONIC_API int bionic_isupper(int ch);
BIONIC_API int bionic_isxdigit(int ch);
BIONIC_API int bionic_tolower(int ch);
BIONIC_API int bionic_toupper(int ch);
BIONIC_API int bionic_isascii(int ch);
BIONIC_API int bionic_toascii(int ch);
BIONIC_API int bionic__tolower(int ch);
BIONIC_API int bionic__toupper(int ch);
BIONIC_API int bionic_isalnum_l(int ch, void* locale);
BIONIC_API int bionic_isalpha_l(int ch, void* locale);
BIONIC_API int bionic_isblank_l(int ch, void* locale);
BIONIC_API int bionic_iscntrl_l(int ch, void* locale);
BIONIC_API int bionic_isdigit_l(int ch, void* locale);
BIONIC_API int bionic_isgraph_l(int ch, void* locale);
BIONIC_API int bionic_islower_l(int ch, void* locale);
BIONIC_API int bionic_isprint_l(int ch, void* locale);
BIONIC_API int bionic_ispunct_l(int ch, void* locale);
BIONIC_API int bionic_isspace_l(int ch, void* locale);
BIONIC_API int bionic_isupper_l(int ch, void* locale);
BIONIC_API int bionic_isxdigit_l(int ch, void* locale);
BIONIC_API int bionic_tolower_l(int ch, void* locale);
BIONIC_API int bionic_toupper_l(int ch, void* locale);

#ifdef __cplusplus
}
#endif
