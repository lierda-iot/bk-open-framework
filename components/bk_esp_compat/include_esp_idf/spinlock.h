/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isolated ESP-IDF spinlock.h compatibility shim.
 * Placed in include_esp_idf/ so it does not collide with Armino's native
 * middleware/driver/spinlock/spinlock.h in non-ESP components.
 */
#ifndef BK_OPEN_FRAMEWORK_ESP_SPINLOCK_H
#define BK_OPEN_FRAMEWORK_ESP_SPINLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPINLOCK_WAIT_FOREVER (-1)
#define SPINLOCK_NO_WAIT      (0)

typedef portMUX_TYPE spinlock_t;

static inline void spinlock_initialize(spinlock_t *lock)
{
    if (lock != NULL) {
        lock->lock = 0U;
    }
}

static inline bool spinlock_acquire(spinlock_t *lock, int32_t timeout)
{
    (void)timeout;
    bk_esp_port_enter_critical(lock);
    return true;
}

static inline void spinlock_release(spinlock_t *lock)
{
    bk_esp_port_exit_critical(lock);
}

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_SPINLOCK_H */
