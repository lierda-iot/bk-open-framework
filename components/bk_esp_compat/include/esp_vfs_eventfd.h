/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Minimal header placeholder for ESP-IDF esp_vfs_eventfd.h.
 * Required by components that unconditionally include this header even when
 * TCP / eventfd features are disabled via Kconfig (e.g. esp-modbus Phase 1 Serial).
 */
#ifndef BK_OPEN_FRAMEWORK_ESP_VFS_EVENTFD_H
#define BK_OPEN_FRAMEWORK_ESP_VFS_EVENTFD_H

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t max_fds;
} esp_vfs_eventfd_config_t;

#define ESP_VFS_EVENTFD_CONFIG_DEFAULT() { .max_fds = 5 }

static inline esp_err_t esp_vfs_eventfd_register(const esp_vfs_eventfd_config_t *config)
{
    (void)config;
    return ESP_ERR_NOT_SUPPORTED;
}

static inline esp_err_t esp_vfs_eventfd_unregister(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_VFS_EVENTFD_H */
