#pragma once
/* WinAnd GNU error()/error_at_line() (guest ABI). */
#include "export.h"
#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API extern void (BIONIC_CALL *bionic_error_print_progname)(void);
#define error_print_progname bionic_error_print_progname
BIONIC_API extern unsigned int bionic_error_message_count;
#define error_message_count bionic_error_message_count
BIONIC_API extern int bionic_error_one_per_line;
#define error_one_per_line bionic_error_one_per_line
BIONIC_API void bionic_error(int status, int errnum, const char* fmt, ...);
BIONIC_API void bionic_error_at_line(int status, int errnum, const char* filename, unsigned int line, const char* fmt, ...);
#ifdef __cplusplus
}
#endif
