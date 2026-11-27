#pragma once

#include "export.h"
#include "libc/time.h"

#pragma push_macro("__reserved")
#undef __reserved
typedef struct {
    unsigned int count;
    int __reserved[3];
} sem_t;
#pragma pop_macro("__reserved")

#define SEM_FAILED ((sem_t*)0)
#define SEM_VALUE_MAX 0x3fffffff

#ifdef __cplusplus
extern "C" {
#endif

BIONIC_API int sem_init(sem_t* sem, int shared, unsigned int value);
BIONIC_API int sem_destroy(sem_t* sem);
BIONIC_API int sem_getvalue(sem_t* sem, int* value);
BIONIC_API int sem_post(sem_t* sem);
BIONIC_API int sem_wait(sem_t* sem);
BIONIC_API int sem_trywait(sem_t* sem);
BIONIC_API int sem_timedwait(sem_t* sem, const struct bionic_timespec* deadline);
BIONIC_API int sem_clockwait(sem_t* sem, int clock, const struct bionic_timespec* deadline);
BIONIC_API int sem_timedwait_monotonic_np(sem_t* sem, const struct bionic_timespec* deadline);
BIONIC_API sem_t* sem_open(const char* name, int flags, ...);
BIONIC_API int sem_close(sem_t* sem);
BIONIC_API int sem_unlink(const char* name);

#ifdef __cplusplus
}
#endif
