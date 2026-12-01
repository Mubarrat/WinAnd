#pragma once

#include <stdio.h>
#include <stdint.h>
#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Win32 callers use this spelling to avoid the UCRT's rename import. */
BIONIC_API int bionic_rename(const char* old_path, const char* new_path);
BIONIC_API int bionic_remove(const char* path);
BIONIC_API int renameat(int old_dirfd, const char* old_path, int new_dirfd, const char* new_path);
#define RENAME_NOREPLACE (1U << 0)
#define RENAME_EXCHANGE (1U << 1)
#define RENAME_WHITEOUT (1U << 2)
BIONIC_API int renameat2(int old_dirfd, const char* old_path, int new_dirfd,
                        const char* new_path, unsigned flags);
typedef struct bionic_stream bionic_stream;
BIONIC_API bionic_stream* bionic_fopen(const char* path, const char* mode);
BIONIC_API bionic_stream* fmemopen(void* buffer, size_t capacity, const char* mode);
BIONIC_API bionic_stream* bionic_fdopen(int fd, const char* mode);
BIONIC_API bionic_stream* bionic_tmpfile(void);
BIONIC_API bionic_stream* bionic_tmpfile64(void);
BIONIC_API int bionic_vprintf(const char* format, const void* args);
BIONIC_API void bionic_flockfile(bionic_stream* stream);
BIONIC_API int bionic_ftrylockfile(bionic_stream* stream);
BIONIC_API void bionic_funlockfile(bionic_stream* stream);
BIONIC_API int bionic_fclose(bionic_stream* stream);
BIONIC_API size_t bionic_fread(void* buffer, size_t size, size_t count, bionic_stream* stream);
BIONIC_API int bionic_feof(bionic_stream* stream);
BIONIC_API void bionic_clearerr(bionic_stream* stream);
BIONIC_API int bionic_fgetc(bionic_stream* stream);
BIONIC_API char* bionic_fgets(char* buffer, int size, bionic_stream* stream);
BIONIC_API int bionic_ungetc(int ch, bionic_stream* stream);
BIONIC_API int64_t getdelim(char** line, size_t* capacity, int delimiter, bionic_stream* stream);
BIONIC_API int64_t getline(char** line, size_t* capacity, bionic_stream* stream);
BIONIC_API void bionic_rewind(bionic_stream* stream);
BIONIC_API void bionic_perror(const char* prefix);
BIONIC_API int bionic_fseek(bionic_stream* stream, int64_t offset, int origin);
BIONIC_API int64_t bionic_ftell(bionic_stream* stream);
BIONIC_API int bionic_fileno(bionic_stream* stream);
BIONIC_API int bionic_ferror(bionic_stream* stream);
BIONIC_API int bionic_fflush(bionic_stream* stream);
BIONIC_API int bionic_setvbuf(bionic_stream* stream, char* buffer, int mode, size_t size);
BIONIC_API void bionic_setbuf(bionic_stream* stream, char* buffer);
BIONIC_API int bionic_fscanf(bionic_stream* stream, const char* pattern, ...);
BIONIC_API int bionic_vfscanf(bionic_stream* stream, const char* pattern, const void* args);
BIONIC_API int bionic_sscanf(const char* input, const char* pattern, ...);
BIONIC_API int bionic_vsscanf(const char* input, const char* pattern, const void* args);
BIONIC_API size_t bionic_fwrite(const void* data, size_t size, size_t count, bionic_stream* stream);
BIONIC_API int bionic_fputs(const char* text, bionic_stream* stream);
BIONIC_API int bionic_fputc(int ch, bionic_stream* stream);
BIONIC_API int bionic_puts(const char* text);
BIONIC_API uint32_t bionic_fgetwc(bionic_stream* stream);
BIONIC_API uint32_t bionic_fputwc(int32_t ch, bionic_stream* stream);
BIONIC_API uint32_t bionic_ungetwc(uint32_t ch, bionic_stream* stream);
BIONIC_API uint32_t bionic_getwchar(void);
BIONIC_API uint32_t bionic_putwchar(int32_t ch);
BIONIC_API int32_t* bionic_fgetws(int32_t* output, int size, bionic_stream* stream);
BIONIC_API int bionic_fputws(const int32_t* text, bionic_stream* stream);

#ifdef __cplusplus
}
#endif
