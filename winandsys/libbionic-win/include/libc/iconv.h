#pragma once

#include <stddef.h>
#include "export.h"

typedef struct bionic_iconv* bionic_iconv_t;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API bionic_iconv_t iconv_open(const char* to, const char* from);
BIONIC_API size_t iconv(bionic_iconv_t converter, char** input, size_t* input_left,
                       char** output, size_t* output_left);
BIONIC_API int iconv_close(bionic_iconv_t converter);

#ifdef __cplusplus
}
#endif
