#pragma once
/* WinAnd crash-detail registration surface. */
#include <stddef.h>
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
struct bionic_crash_detail;
BIONIC_API int bionic_android_crash_detail_register(const struct bionic_crash_detail* detail);
BIONIC_API int bionic_android_crash_detail_unregister(const struct bionic_crash_detail* detail);
BIONIC_API int bionic_android_crash_detail_replace_name(const struct bionic_crash_detail* detail, const char* name);
BIONIC_API int bionic_android_crash_detail_replace_data(const struct bionic_crash_detail* detail, const char* data);
#ifdef __cplusplus
}
#endif
