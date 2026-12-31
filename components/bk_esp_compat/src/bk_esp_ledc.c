/* SPDX-License-Identifier: Apache-2.0 */
#include "../include_esp_idf/driver/ledc.h"

#include <string.h>

#if BK_OF_TARGET_ARMINO && defined(CONFIG_ISP) && CONFIG_ISP
/* Forward-declare to avoid coupling bk_esp_compat to avdk_driver private headers */
extern int bk_cis_auxs_clock_enable(uint32_t clk, uint32_t gpio, uint8_t enable);
#endif

typedef struct {
    bool active;
    int gpio_num;
    ledc_timer_t timer_sel;
    uint32_t freq_hz;
} bk_esp_ledc_ch_state_t;

static uint32_t s_timer_freq[LEDC_TIMER_MAX];
static bk_esp_ledc_ch_state_t s_ch_state[LEDC_CHANNEL_MAX];

esp_err_t ledc_timer_config(const ledc_timer_config_t *timer_conf)
{
    if (timer_conf == NULL || (unsigned)timer_conf->timer_num >= LEDC_TIMER_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (timer_conf->deconfigure) {
        s_timer_freq[timer_conf->timer_num] = 0U;
        return ESP_OK;
    }
    if (timer_conf->freq_hz == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    s_timer_freq[timer_conf->timer_num] = timer_conf->freq_hz;
    return ESP_OK;
}

esp_err_t ledc_channel_config(const ledc_channel_config_t *ledc_conf)
{
    if (ledc_conf == NULL ||
        (unsigned)ledc_conf->channel >= LEDC_CHANNEL_MAX ||
        (unsigned)ledc_conf->timer_sel >= LEDC_TIMER_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t freq = s_timer_freq[ledc_conf->timer_sel];
    s_ch_state[ledc_conf->channel].active = true;
    s_ch_state[ledc_conf->channel].gpio_num = ledc_conf->gpio_num;
    s_ch_state[ledc_conf->channel].timer_sel = ledc_conf->timer_sel;
    s_ch_state[ledc_conf->channel].freq_hz = freq;

#if BK_OF_TARGET_ARMINO && defined(CONFIG_ISP) && CONFIG_ISP
    /* Route high-frequency camera XCLK (>= 1 MHz) to BK7259 CIS AUXS clock generator */
    if (ledc_conf->gpio_num >= 0 && freq >= 1000000U) {
        (void)bk_cis_auxs_clock_enable(freq, (uint32_t)ledc_conf->gpio_num, 1U);
    }
#endif
    return ESP_OK;
}

esp_err_t ledc_stop(ledc_mode_t speed_mode, ledc_channel_t channel, uint32_t idle_level)
{
    (void)speed_mode;
    (void)idle_level;
    if ((unsigned)channel >= LEDC_CHANNEL_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

#if BK_OF_TARGET_ARMINO && defined(CONFIG_ISP) && CONFIG_ISP
    if (s_ch_state[channel].active && s_ch_state[channel].gpio_num >= 0 && s_ch_state[channel].freq_hz >= 1000000U) {
        (void)bk_cis_auxs_clock_enable(s_ch_state[channel].freq_hz, (uint32_t)s_ch_state[channel].gpio_num, 0U);
    }
#endif

    memset(&s_ch_state[channel], 0, sizeof(s_ch_state[channel]));
    return ESP_OK;
}

bool bk_esp_ledc_get_channel_state(ledc_channel_t channel, int *out_gpio, uint32_t *out_freq_hz)
{
    if ((unsigned)channel >= LEDC_CHANNEL_MAX) {
        return false;
    }
    if (out_gpio != NULL) {
        *out_gpio = s_ch_state[channel].gpio_num;
    }
    if (out_freq_hz != NULL) {
        *out_freq_hz = s_ch_state[channel].freq_hz;
    }
    return s_ch_state[channel].active;
}
