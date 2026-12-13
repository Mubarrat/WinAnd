#pragma once
/* WinAnd getopt_long declarations (guest ABI uses bionic_ symbols). */
#include <stddef.h>
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
#define no_argument 0
#define required_argument 1
#define optional_argument 2
struct bionic_option {
    const char* name;
    int has_arg;
    int* flag;
    int val;
};
BIONIC_API extern char* bionic_optarg;
#define optarg bionic_optarg
BIONIC_API extern int bionic_optind;
#define optind bionic_optind
BIONIC_API extern int bionic_opterr;
#define opterr bionic_opterr
BIONIC_API extern int bionic_optopt;
#define optopt bionic_optopt
BIONIC_API extern int bionic_optreset;
#define optreset bionic_optreset
BIONIC_API int bionic_getopt_long(int argc, char* const* argv, const char* options, const struct bionic_option* long_options, int* long_index);
BIONIC_API int bionic_getopt_long_only(int argc, char* const* argv, const char* options, const struct bionic_option* long_options, int* long_index);
BIONIC_API int bionic_getsubopt(char** optionp, const char* const* tokens, char** valuep);
#ifdef __cplusplus
}
#endif
