#pragma once

#include <stdint.h>
#include "export.h"

#define DT_UNKNOWN 0
#define DT_FIFO 1
#define DT_CHR 2
#define DT_DIR 4
#define DT_BLK 6
#define DT_REG 8
#define DT_LNK 10
#define DT_SOCK 12
#define DT_WHT 14

#define BIONIC_DIRENT_FIELDS \
    uint64_t d_ino; \
    int64_t d_off; \
    uint16_t d_reclen; \
    uint8_t d_type; \
    char d_name[256];

struct dirent { BIONIC_DIRENT_FIELDS };
struct dirent64 { BIONIC_DIRENT_FIELDS };
#undef BIONIC_DIRENT_FIELDS

#define _DIRENT_HAVE_D_RECLEN
#define _DIRENT_HAVE_D_OFF
#define _DIRENT_HAVE_D_TYPE
#define d_fileno d_ino

typedef struct DIR DIR;

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API DIR* opendir(const char* path);
BIONIC_API DIR* fdopendir(int fd);
BIONIC_API struct dirent* readdir(DIR* directory);
BIONIC_API struct dirent64* readdir64(DIR* directory);
BIONIC_API int dirfd(DIR* directory);
BIONIC_API void rewinddir(DIR* directory);
BIONIC_API int64_t telldir(DIR* directory);
BIONIC_API void seekdir(DIR* directory, int64_t location);
BIONIC_API int closedir(DIR* directory);
BIONIC_API int readdir_r(DIR* directory, struct dirent* entry, struct dirent** result);
BIONIC_API int readdir64_r(DIR* directory, struct dirent64* entry, struct dirent64** result);

typedef int (BIONIC_CALL *bionic_dirent_filter)(const struct dirent*);
typedef int (BIONIC_CALL *bionic_dirent64_filter)(const struct dirent64*);
typedef int (BIONIC_CALL *bionic_dirent_compare)(const struct dirent**, const struct dirent**);
typedef int (BIONIC_CALL *bionic_dirent64_compare)(const struct dirent64**, const struct dirent64**);

BIONIC_API int alphasort(const struct dirent** left, const struct dirent** right);
BIONIC_API int alphasort64(const struct dirent64** left, const struct dirent64** right);
BIONIC_API int scandir(const char* path, struct dirent*** entries, bionic_dirent_filter filter,
                       bionic_dirent_compare compare);
BIONIC_API int scandir64(const char* path, struct dirent64*** entries, bionic_dirent64_filter filter,
                         bionic_dirent64_compare compare);
BIONIC_API int scandirat(int dirfd, const char* path, struct dirent*** entries,
                         bionic_dirent_filter filter, bionic_dirent_compare compare);
BIONIC_API int scandirat64(int dirfd, const char* path, struct dirent64*** entries,
                           bionic_dirent64_filter filter, bionic_dirent64_compare compare);

#ifdef __cplusplus
}
#endif
