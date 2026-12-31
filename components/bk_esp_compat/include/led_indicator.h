/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Espressif Component Registry 'espressif/led_indicator' v2.x API adapter
 * backed directly by bk_led_effect (priority preemption & PWM breathing/blink engine).
 */
#ifndef BK_OPEN_FRAMEWORK_LED_INDICATOR_H
#define BK_OPEN_FRAMEWORK_LED_INDICATOR_H

#include <stdbool.h>
#include <stdint.h>
#include "bk_led_effect.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bk_led_indicator_ctx *led_indicator_handle_t;

typedef enum {
    LED_BLINK_STOP = -1,
    LED_BLINK_HOLD = 0,
    LED_BLINK_BREATHE,
    LED_BLINK_BRIGHTNESS,
    LED_BLINK_RGB,
    LED_BLINK_RGB_RING,
    LED_BLINK_HSV,
    LED_BLINK_HSV_RING,
    LED_BLINK_LOOP,
} blink_step_type_t;

typedef struct {
    blink_step_type_t type;
    uint32_t value;
    uint32_t hold_time_ms;
} blink_step_t;

/* Default built-in blink types matching espressif/led_indicator conventions */
typedef enum {
    BLINK_FACTORY_RESET = 0,
    BLINK_UPDATING,
    BLINK_CONNECTED,
    BLINK_PROVISIONED,
    BLINK_CONNECTING,
    BLINK_RECONNECTING,
    BLINK_PROVISIONING,
    BLINK_FAST,
    BLINK_SLOW,
    BLINK_BREATHE,
    BLINK_DOUBLE_RED,
    BLINK_MAX,
} led_indicator_blink_type_t;

typedef struct {
    blink_step_t const **blink_lists;
    uint16_t blink_list_num;
    int32_t gpio_num; /* optional convenience for v1-style led_indicator_create */
} led_indicator_config_t;

typedef struct {
    bool is_active_level_high;
    int32_t gpio_num;
} led_indicator_gpio_config_t;

/* Espressif led_indicator v2.x device constructor */
esp_err_t led_indicator_new_gpio_device(const led_indicator_config_t *led_config,
                                        const led_indicator_gpio_config_t *gpio_cfg,
                                        led_indicator_handle_t *handle);

/* Convenience v1.x constructor */
led_indicator_handle_t led_indicator_create(const led_indicator_config_t *config);

esp_err_t led_indicator_delete(led_indicator_handle_t handle);

/* Standard Espressif 2-argument start/stop & preempt APIs */
esp_err_t led_indicator_start(led_indicator_handle_t handle, int blink_type);
esp_err_t led_indicator_stop(led_indicator_handle_t handle, int blink_type);
esp_err_t led_indicator_preempt_start(led_indicator_handle_t handle, int blink_type);
esp_err_t led_indicator_preempt_stop(led_indicator_handle_t handle, int blink_type);

esp_err_t led_indicator_set_on_off(led_indicator_handle_t handle, bool on_off);
esp_err_t led_indicator_set_brightness(led_indicator_handle_t handle, uint32_t brightness);
uint8_t led_indicator_get_brightness(led_indicator_handle_t handle);

/* Helper to inspect underlying bk_led_effect active pattern in tests/diagnostics */
bk_led_pattern_t bk_led_indicator_get_active_pattern(led_indicator_handle_t handle);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_LED_INDICATOR_H */
