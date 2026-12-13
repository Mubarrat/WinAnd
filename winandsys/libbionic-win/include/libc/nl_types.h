#pragma once
/* WinAnd nl_types shim (catalog functions return ENOSYS). */
#include "export.h"
typedef struct bionic_nl_cat { int fd; }* nl_catd;
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API nl_catd bionic_catopen(const char* name, int flag);
BIONIC_API char* bionic_catgets(nl_catd catd, int set, int msg, const char* string);
BIONIC_API int bionic_catclose(nl_catd catd);
#ifdef __cplusplus
}
#endif
