#pragma once
#include "libc/stdio.h"

struct mntent {
    char* mnt_fsname;
    char* mnt_dir;
    char* mnt_type;
    char* mnt_opts;
    int mnt_freq;
    int mnt_passno;
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API bionic_stream* setmntent(const char* path, const char* mode);
BIONIC_API struct mntent* getmntent(bionic_stream* stream);
BIONIC_API struct mntent* getmntent_r(bionic_stream* stream, struct mntent* entry, char* buffer, int size);
BIONIC_API int endmntent(bionic_stream* stream);
#ifdef __cplusplus
}
#endif
