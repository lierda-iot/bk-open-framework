/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_DRIVER_RTC_IO_H
#define BK_OPEN_FRAMEWORK_ESP_DRIVER_RTC_IO_H

#include "esp_err.h"
#include "soc/gpio_num.h"
#include "soc/soc_caps.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline esp_err_t rtc_gpio_deinit(gpio_num_t gpio_num)
{
    (void)gpio_num;
    return ESP_ERR_NOT_SUPPORTED;
}

static inline int rtc_gpio_get_level(gpio_num_t gpio_num)
{
    (void)gpio_num;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_DRIVER_RTC_IO_H */
