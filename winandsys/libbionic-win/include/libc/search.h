#pragma once

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (BIONIC_CALL *bionic_search_compare)(const void*, const void*);
typedef void (BIONIC_CALL *bionic_search_free)(void*);

BIONIC_API void* tsearch(const void* key, void** root, bionic_search_compare compare);
BIONIC_API void* tfind(const void* key, void* const* root, bionic_search_compare compare);
BIONIC_API void* tdelete(const void* key, void** root, bionic_search_compare compare);
BIONIC_API void tdestroy(void* root, bionic_search_free free_key);

#ifdef __cplusplus
}
#endif
