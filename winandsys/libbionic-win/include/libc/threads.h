#pragma once
/* WinAnd C11 threads.h: implemented on top of pthread primitives. */
#include <stddef.h>
#include <stdint.h>
#include "export.h"
#include "libc/pthread.h"
#include "libc/time.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef int64_t bionic_thrd_t;
typedef int bionic_thrd_error;
typedef void* (*bionic_thrd_start_t)(void*);
typedef struct { pthread_mutex_t mutex; } bionic_mtx_t;
typedef struct { pthread_cond_t cond; } bionic_cnd_t;
typedef struct { int key; } bionic_tss_t;
#define thrd_success 0
#define thrd_nomem 1
#define thrd_timedout 2
#define thrd_busy 3
#define thrd_error 4
#define mtx_plain 0
#define mtx_recursive 1
#define mtx_timed 2
typedef void (BIONIC_CALL *bionic_tss_dtor_t)(void*);
#ifndef TIME_UTC
#define TIME_UTC 1
#endif
BIONIC_API int bionic_thrd_create(bionic_thrd_t* thr, bionic_thrd_start_t func, void* arg);
BIONIC_API int bionic_thrd_detach(bionic_thrd_t thr);
BIONIC_API int bionic_thrd_join(bionic_thrd_t thr, void** res);
BIONIC_API void bionic_thrd_exit(int res);
BIONIC_API bionic_thrd_t bionic_thrd_current(void);
BIONIC_API int bionic_thrd_equal(bionic_thrd_t a, bionic_thrd_t b);
BIONIC_API int bionic_thrd_sleep(const struct bionic_timespec* duration, struct bionic_timespec* remaining);
BIONIC_API void bionic_thrd_yield(void);
BIONIC_API int bionic_mtx_init(bionic_mtx_t* mtx, int type);
BIONIC_API int bionic_mtx_destroy(bionic_mtx_t* mtx);
BIONIC_API int bionic_mtx_lock(bionic_mtx_t* mtx);
BIONIC_API int bionic_mtx_trylock(bionic_mtx_t* mtx);
BIONIC_API int bionic_mtx_timedlock(bionic_mtx_t* mtx, const struct bionic_timespec* ts);
BIONIC_API int bionic_mtx_unlock(bionic_mtx_t* mtx);
BIONIC_API int bionic_cnd_init(bionic_cnd_t* cnd);
BIONIC_API int bionic_cnd_destroy(bionic_cnd_t* cnd);
BIONIC_API int bionic_cnd_wait(bionic_cnd_t* cnd, bionic_mtx_t* mtx);
BIONIC_API int bionic_cnd_signal(bionic_cnd_t* cnd);
BIONIC_API int bionic_cnd_broadcast(bionic_cnd_t* cnd);
BIONIC_API int bionic_cnd_timedwait(bionic_cnd_t* cnd, bionic_mtx_t* mtx, const struct bionic_timespec* ts);
BIONIC_API int bionic_tss_create(bionic_tss_t* tss_key, bionic_tss_dtor_t destructor);
BIONIC_API void bionic_tss_delete(bionic_tss_t tss_key);
BIONIC_API void* bionic_tss_get(bionic_tss_t tss_key);
BIONIC_API int bionic_tss_set(bionic_tss_t tss_key, void* val);
BIONIC_API void bionic_call_once(int* once_flag, void (BIONIC_CALL *init_routine)(void));
#ifdef __cplusplus
}
#endif
