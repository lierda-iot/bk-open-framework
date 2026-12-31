/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_SNTP_H
#define BK_OPEN_FRAMEWORK_ESP_SNTP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_SNTP_OPMODE_POLL = 0,
    ESP_SNTP_OPMODE_LISTENONLY = 1,
} esp_sntp_operatingmode_t;

#ifndef SNTP_OPMODE_POLL
#define SNTP_OPMODE_POLL ESP_SNTP_OPMODE_POLL
#endif

static inline bool esp_sntp_enabled(void)
{
    return true;
}

static inline void esp_sntp_setoperatingmode(esp_sntp_operatingmode_t operating_mode)
{
    (void)operating_mode;
}

static inline void esp_sntp_setservername(uint8_t idx, const char *server)
{
    (void)idx;
    (void)server;
}

static inline void esp_sntp_init(void)
{
}

static inline void esp_sntp_stop(void)
{
}

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_SNTP_H */
