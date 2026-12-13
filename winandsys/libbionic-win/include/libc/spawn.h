#pragma once
/* WinAnd posix_spawn surface: declarations only; spawn returns ENOSYS. */
#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/signal.h"
#include "libc/sched.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct bionic_posix_spawnattr* bionic_posix_spawnattr_t;
typedef struct bionic_posix_spawn_file_actions* bionic_posix_spawn_file_actions_t;
BIONIC_API int bionic_posix_spawn(int* pid, const char* path, const bionic_posix_spawn_file_actions_t* actions, const bionic_posix_spawnattr_t* attr, char* const* argv, char* const* envp);
BIONIC_API int bionic_posix_spawnp(int* pid, const char* file, const bionic_posix_spawn_file_actions_t* actions, const bionic_posix_spawnattr_t* attr, char* const* argv, char* const* envp);
BIONIC_API int bionic_posix_spawnattr_init(bionic_posix_spawnattr_t* attr);
BIONIC_API int bionic_posix_spawnattr_destroy(bionic_posix_spawnattr_t* attr);
BIONIC_API int bionic_posix_spawnattr_getflags(const bionic_posix_spawnattr_t* attr, short* flags);
BIONIC_API int bionic_posix_spawnattr_setflags(bionic_posix_spawnattr_t* attr, short flags);
BIONIC_API int bionic_posix_spawn_file_actions_init(bionic_posix_spawn_file_actions_t* actions);
BIONIC_API int bionic_posix_spawn_file_actions_destroy(bionic_posix_spawn_file_actions_t* actions);
BIONIC_API int bionic_posix_spawn_file_actions_addclose(bionic_posix_spawn_file_actions_t* actions, int fd);
BIONIC_API int bionic_posix_spawn_file_actions_adddup2(bionic_posix_spawn_file_actions_t* actions, int fd, int newfd);
BIONIC_API int bionic_posix_spawn_file_actions_addopen(bionic_posix_spawn_file_actions_t* actions, int fd, const char* path, int flags, uint32_t mode);
#ifdef __cplusplus
}
#endif
