/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_LOG_H
#define BK_OPEN_FRAMEWORK_ESP_LOG_H

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

#if defined(BEKEN_PLATFORM)
#include <components/log.h>
#else
#include <stdio.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ESP_LOG_NONE = 0,
    ESP_LOG_ERROR,
    ESP_LOG_WARN,
    ESP_LOG_INFO,
    ESP_LOG_DEBUG,
    ESP_LOG_VERBOSE,
} esp_log_level_t;

void esp_log_level_set(const char *tag, esp_log_level_t level);
esp_log_level_t esp_log_level_get(const char *tag);
uint32_t esp_log_timestamp(void);
void esp_log_buffer_hex_internal(const char *tag, const void *buffer, uint16_t buff_len, esp_log_level_t level);

#if defined(BEKEN_PLATFORM)
#define ESP_LOGE(tag, fmt, ...) BK_LOGE((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) BK_LOGW((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) BK_LOGI((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#else
#define ESP_LOGE(tag, fmt, ...)                                                      \
    do {                                                                             \
        if (esp_log_level_get(tag) >= ESP_LOG_ERROR) {                               \
            fprintf(stderr, "E (%s): " fmt "\n", (tag), ##__VA_ARGS__);              \
        }                                                                            \
    } while (0)
#define ESP_LOGW(tag, fmt, ...)                                                      \
    do {                                                                             \
        if (esp_log_level_get(tag) >= ESP_LOG_WARN) {                                \
            fprintf(stderr, "W (%s): " fmt "\n", (tag), ##__VA_ARGS__);              \
        }                                                                            \
    } while (0)
#define ESP_LOGI(tag, fmt, ...)                                                      \
    do {                                                                             \
        if (esp_log_level_get(tag) >= ESP_LOG_INFO) {                                \
            fprintf(stdout, "I (%s): " fmt "\n", (tag), ##__VA_ARGS__);              \
        }                                                                            \
    } while (0)
#endif

#define ESP_LOGD(tag, fmt, ...)                                                      \
    do {                                                                             \
        if (esp_log_level_get(tag) >= ESP_LOG_DEBUG) {                               \
            fprintf(stdout, "D (%s): " fmt "\n", (tag), ##__VA_ARGS__);              \
        }                                                                            \
    } while (0)

#define ESP_LOGV(tag, fmt, ...)                                                      \
    do {                                                                             \
        if (esp_log_level_get(tag) >= ESP_LOG_VERBOSE) {                             \
            fprintf(stdout, "V (%s): " fmt "\n", (tag), ##__VA_ARGS__);              \
        }                                                                            \
    } while (0)

#define ESP_LOG_BUFFER_HEX_LEVEL(tag, buffer, buff_len, level) \
    esp_log_buffer_hex_internal((tag), (buffer), (uint16_t)(buff_len), (level))
#define ESP_LOG_BUFFER_HEX(tag, buffer, buff_len) \
    ESP_LOG_BUFFER_HEX_LEVEL((tag), (buffer), (buff_len), ESP_LOG_INFO)
#define ESP_LOG_BUFFER_HEXDUMP(tag, buffer, buff_len, level) \
    ESP_LOG_BUFFER_HEX_LEVEL((tag), (buffer), (uint16_t)(buff_len), (level))

#define ESP_EARLY_LOGE(tag, fmt, ...) ESP_LOGE(tag, fmt, ##__VA_ARGS__)
#define ESP_EARLY_LOGW(tag, fmt, ...) ESP_LOGW(tag, fmt, ##__VA_ARGS__)
#define ESP_EARLY_LOGI(tag, fmt, ...) ESP_LOGI(tag, fmt, ##__VA_ARGS__)
#define ESP_EARLY_LOGD(tag, fmt, ...) ESP_LOGD(tag, fmt, ##__VA_ARGS__)
#define ESP_EARLY_LOGV(tag, fmt, ...) ESP_LOGV(tag, fmt, ##__VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_LOG_H */
