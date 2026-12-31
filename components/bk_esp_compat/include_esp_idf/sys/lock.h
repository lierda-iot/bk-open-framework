/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isolated ESP-IDF Newlib <sys/lock.h> compatibility shim.
 * - On Armino (BEKEN_PLATFORM): chains into toolchain Newlib <sys/lock.h> via
 *   #include_next so standard _LOCK_T / _LOCK_RECURSIVE_T remain intact, then
 *   adds ESP-IDF's _lock_t API backed by bk_port_mutex_t.
 * - On Host: implements _lock_t backed by pthread_mutex_t.
 */
#ifndef BK_OPEN_FRAMEWORK_ESP_SYS_LOCK_H
#define BK_OPEN_FRAMEWORK_ESP_SYS_LOCK_H

#if defined(BEKEN_PLATFORM)
#include_next <sys/lock.h>
#include "bk_port_os.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *_lock_t;

static inline void _lock_init(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    bk_port_mutex_t mtx = NULL;
    if (bk_port_mutex_create(false, &mtx) == BK_OK) {
        *lock = (void *)mtx;
    } else {
        *lock = NULL;
    }
}

static inline void _lock_init_recursive(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    bk_port_mutex_t mtx = NULL;
    if (bk_port_mutex_create(true, &mtx) == BK_OK) {
        *lock = (void *)mtx;
    } else {
        *lock = NULL;
    }
}

static inline void _lock_close(_lock_t *lock)
{
    if (lock == NULL || *lock == NULL) {
        return;
    }
    bk_port_mutex_destroy((bk_port_mutex_t)(*lock));
    *lock = NULL;
}

static inline void _lock_close_recursive(_lock_t *lock)
{
    _lock_close(lock);
}

static inline void _lock_acquire(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    if (*lock == NULL) {
        _lock_init(lock);
    }
    if (*lock != NULL) {
        (void)bk_port_mutex_lock((bk_port_mutex_t)(*lock), UINT32_MAX);
    }
}

static inline void _lock_acquire_recursive(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    if (*lock == NULL) {
        _lock_init_recursive(lock);
    }
    if (*lock != NULL) {
        (void)bk_port_mutex_lock((bk_port_mutex_t)(*lock), UINT32_MAX);
    }
}

static inline int _lock_try_acquire(_lock_t *lock)
{
    if (lock == NULL) {
        return -1;
    }
    if (*lock == NULL) {
        _lock_init(lock);
    }
    if (*lock == NULL) {
        return -1;
    }
    return (bk_port_mutex_lock((bk_port_mutex_t)(*lock), 0U) == BK_OK) ? 0 : -1;
}

static inline void _lock_release(_lock_t *lock)
{
    if (lock != NULL && *lock != NULL) {
        (void)bk_port_mutex_unlock((bk_port_mutex_t)(*lock));
    }
}

static inline void _lock_release_recursive(_lock_t *lock)
{
    _lock_release(lock);
}

#ifdef __cplusplus
}
#endif

#else /* Host POSIX */

#include <pthread.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void *_lock_t;

static inline void _lock_init(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(*m));
    if (m != NULL) {
        pthread_mutex_init(m, NULL);
    }
    *lock = (void *)m;
}

static inline void _lock_init_recursive(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    pthread_mutex_t *m = (pthread_mutex_t *)calloc(1, sizeof(*m));
    if (m != NULL) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(m, &attr);
        pthread_mutexattr_destroy(&attr);
    }
    *lock = (void *)m;
}

static inline void _lock_close(_lock_t *lock)
{
    if (lock == NULL || *lock == NULL) {
        return;
    }
    pthread_mutex_t *m = (pthread_mutex_t *)(*lock);
    pthread_mutex_destroy(m);
    free(m);
    *lock = NULL;
}

static inline void _lock_close_recursive(_lock_t *lock)
{
    _lock_close(lock);
}

static inline void _lock_acquire(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    if (*lock == NULL) {
        _lock_init(lock);
    }
    if (*lock != NULL) {
        (void)pthread_mutex_lock((pthread_mutex_t *)(*lock));
    }
}

static inline void _lock_acquire_recursive(_lock_t *lock)
{
    if (lock == NULL) {
        return;
    }
    if (*lock == NULL) {
        _lock_init_recursive(lock);
    }
    if (*lock != NULL) {
        (void)pthread_mutex_lock((pthread_mutex_t *)(*lock));
    }
}

static inline int _lock_try_acquire(_lock_t *lock)
{
    if (lock == NULL) {
        return -1;
    }
    if (*lock == NULL) {
        _lock_init(lock);
    }
    if (*lock == NULL) {
        return -1;
    }
    return pthread_mutex_trylock((pthread_mutex_t *)(*lock));
}

static inline void _lock_release(_lock_t *lock)
{
    if (lock != NULL && *lock != NULL) {
        (void)pthread_mutex_unlock((pthread_mutex_t *)(*lock));
    }
}

static inline void _lock_release_recursive(_lock_t *lock)
{
    _lock_release(lock);
}

#ifdef __cplusplus
}
#endif

#endif /* BEKEN_PLATFORM */

#endif /* BK_OPEN_FRAMEWORK_ESP_SYS_LOCK_H */
