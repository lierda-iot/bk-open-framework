/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_err.h"

#if BK_OF_TARGET_ARMINO
#include <common/bk_include.h>
#include <os/os.h>
#define gpio_config_t    bk_armino_gpio_config_t
#define gpio_int_type_t  bk_armino_gpio_int_type_t
#define gpio_pull_mode_t bk_armino_gpio_pull_mode_t
#define gpio_isr_t       bk_armino_gpio_isr_t
#include <driver/gpio.h>
#undef gpio_isr_t
#undef gpio_pull_mode_t
#undef gpio_int_type_t
#undef gpio_config_t
#else
#include <pthread.h>
#endif

#include "../include_esp_idf/driver/gpio.h"
#include "esp_sleep.h"

#include <string.h>

typedef struct {
    gpio_mode_t mode;
    gpio_pull_mode_t pull;
    gpio_int_type_t intr_type;
    bool intr_enabled;
    int level;
    gpio_isr_t isr_fn;
    void *isr_arg;
} bk_esp_gpio_slot_t;

static bk_esp_gpio_slot_t s_gpios[SOC_GPIO_PIN_COUNT];
static bool s_isr_service_installed = false;

#if !BK_OF_TARGET_ARMINO
static pthread_mutex_t s_gpio_lock = PTHREAD_MUTEX_INITIALIZER;
typedef int bk_esp_gpio_lock_state_t;
static inline bk_esp_gpio_lock_state_t gpio_lock(void)
{
    (void)pthread_mutex_lock(&s_gpio_lock);
    return 0;
}
static inline void gpio_unlock(bk_esp_gpio_lock_state_t st)
{
    (void)st;
    (void)pthread_mutex_unlock(&s_gpio_lock);
}
#else
typedef uint32_t bk_esp_gpio_lock_state_t;
static inline bk_esp_gpio_lock_state_t gpio_lock(void)
{
    return rtos_enter_critical();
}
static inline void gpio_unlock(bk_esp_gpio_lock_state_t st)
{
    rtos_exit_critical(st);
}

static void armino_gpio_isr_trampoline(gpio_id_t gpio_id)
{
    if ((int)gpio_id >= 0 && (int)gpio_id < SOC_GPIO_PIN_COUNT) {
        gpio_isr_t fn = s_gpios[gpio_id].isr_fn;
        void *arg = s_gpios[gpio_id].isr_arg;
        if (fn != NULL && s_gpios[gpio_id].intr_enabled) {
            fn(arg);
        }
    }
}
#endif

esp_err_t gpio_config(const gpio_config_t *pGPIOConfig)
{
    if (pGPIOConfig == NULL || pGPIOConfig->pin_bit_mask == 0ULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int pin = 0; pin < SOC_GPIO_PIN_COUNT; ++pin) {
        if ((pGPIOConfig->pin_bit_mask & (1ULL << pin)) == 0ULL) {
            continue;
        }
        esp_err_t err = gpio_set_direction((gpio_num_t)pin, pGPIOConfig->mode);
        if (err != ESP_OK) {
            return err;
        }
        gpio_pull_mode_t pull = GPIO_FLOATING;
        if (pGPIOConfig->pull_up_en == GPIO_PULLUP_ENABLE &&
            pGPIOConfig->pull_down_en == GPIO_PULLDOWN_ENABLE) {
            pull = GPIO_PULLUP_PULLDOWN;
        } else if (pGPIOConfig->pull_up_en == GPIO_PULLUP_ENABLE) {
            pull = GPIO_PULLUP_ONLY;
        } else if (pGPIOConfig->pull_down_en == GPIO_PULLDOWN_ENABLE) {
            pull = GPIO_PULLDOWN_ONLY;
        }
        err = gpio_set_pull_mode((gpio_num_t)pin, pull);
        if (err != ESP_OK) {
            return err;
        }
        err = gpio_set_intr_type((gpio_num_t)pin, pGPIOConfig->intr_type);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t gpio_reset_pin(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    memset(&s_gpios[gpio_num], 0, sizeof(s_gpios[gpio_num]));
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    (void)bk_gpio_disable_interrupt((gpio_id_t)gpio_num);
    (void)bk_gpio_disable_output((gpio_id_t)gpio_num);
    (void)bk_gpio_disable_input((gpio_id_t)gpio_num);
#endif
    return ESP_OK;
}

esp_err_t gpio_set_direction(gpio_num_t gpio_num, gpio_mode_t mode)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].mode = mode;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    if (mode == GPIO_MODE_DISABLE) {
        (void)bk_gpio_disable_input((gpio_id_t)gpio_num);
        (void)bk_gpio_disable_output((gpio_id_t)gpio_num);
    } else {
        if ((mode & GPIO_MODE_INPUT) != 0) {
            (void)bk_gpio_enable_input((gpio_id_t)gpio_num);
        } else {
            (void)bk_gpio_disable_input((gpio_id_t)gpio_num);
        }
        if ((mode & GPIO_MODE_OUTPUT) != 0) {
            (void)bk_gpio_enable_output((gpio_id_t)gpio_num);
        } else {
            (void)bk_gpio_disable_output((gpio_id_t)gpio_num);
        }
    }
#endif
    return ESP_OK;
}

esp_err_t gpio_set_pull_mode(gpio_num_t gpio_num, gpio_pull_mode_t pull)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].pull = pull;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    if (pull == GPIO_PULLUP_ONLY) {
        (void)bk_gpio_enable_pull((gpio_id_t)gpio_num);
        (void)bk_gpio_pull_up((gpio_id_t)gpio_num);
    } else if (pull == GPIO_PULLDOWN_ONLY) {
        (void)bk_gpio_enable_pull((gpio_id_t)gpio_num);
        (void)bk_gpio_pull_down((gpio_id_t)gpio_num);
    } else {
        (void)bk_gpio_disable_pull((gpio_id_t)gpio_num);
    }
#endif
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    int lvl = level ? 1 : 0;
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].level = lvl;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    if (lvl) {
        (void)bk_gpio_set_output_high((gpio_id_t)gpio_num);
    } else {
        (void)bk_gpio_set_output_low((gpio_id_t)gpio_num);
    }
#endif
    return ESP_OK;
}

int gpio_get_level(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return 0;
    }
#if BK_OF_TARGET_ARMINO
    return bk_gpio_get_input((gpio_id_t)gpio_num) ? 1 : 0;
#else
    bk_esp_gpio_lock_state_t st = gpio_lock();
    int lvl = s_gpios[gpio_num].level;
    gpio_unlock(st);
    return lvl;
#endif
}

esp_err_t gpio_set_intr_type(gpio_num_t gpio_num, gpio_int_type_t intr_type)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
#if BK_OF_TARGET_ARMINO
    if (intr_type == GPIO_INTR_ANYEDGE) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].intr_type = intr_type;
    if (intr_type == GPIO_INTR_DISABLE) {
        s_gpios[gpio_num].intr_enabled = false;
    }
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    gpio_int_type_t mapped = intr_type;
    if (mapped == GPIO_INTR_DISABLE) {
        (void)bk_gpio_disable_interrupt((gpio_id_t)gpio_num);
    } else if (mapped == GPIO_INTR_POSEDGE) {
        (void)bk_gpio_set_interrupt_type((gpio_id_t)gpio_num, GPIO_INT_TYPE_RISING_EDGE);
    } else if (mapped == GPIO_INTR_NEGEDGE) {
        (void)bk_gpio_set_interrupt_type((gpio_id_t)gpio_num, GPIO_INT_TYPE_FALLING_EDGE);
    } else if (mapped == GPIO_INTR_LOW_LEVEL) {
        (void)bk_gpio_set_interrupt_type((gpio_id_t)gpio_num, GPIO_INT_TYPE_LOW_LEVEL);
    } else if (mapped == GPIO_INTR_HIGH_LEVEL) {
        (void)bk_gpio_set_interrupt_type((gpio_id_t)gpio_num, GPIO_INT_TYPE_HIGH_LEVEL);
    }
#endif
    return ESP_OK;
}

esp_err_t gpio_intr_enable(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].intr_enabled = true;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    (void)bk_gpio_enable_interrupt((gpio_id_t)gpio_num);
#endif
    return ESP_OK;
}

esp_err_t gpio_intr_disable(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].intr_enabled = false;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    (void)bk_gpio_disable_interrupt((gpio_id_t)gpio_num);
#endif
    return ESP_OK;
}

esp_err_t gpio_wakeup_enable(gpio_num_t gpio_num, gpio_int_type_t intr_type)
{
    return gpio_set_intr_type(gpio_num, intr_type);
}

esp_err_t gpio_wakeup_disable(gpio_num_t gpio_num)
{
    return gpio_intr_disable(gpio_num);
}

esp_err_t gpio_install_isr_service(int intr_alloc_flags)
{
    (void)intr_alloc_flags;
    bk_esp_gpio_lock_state_t st = gpio_lock();
    if (s_isr_service_installed) {
        gpio_unlock(st);
        return ESP_ERR_INVALID_STATE;
    }
    s_isr_service_installed = true;
    gpio_unlock(st);
    return ESP_OK;
}

void gpio_uninstall_isr_service(void)
{
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_isr_service_installed = false;
    gpio_unlock(st);
}

esp_err_t gpio_isr_handler_add(gpio_num_t gpio_num, gpio_isr_t isr_handler, void *args)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num) || isr_handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].isr_fn = isr_handler;
    s_gpios[gpio_num].isr_arg = args;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    (void)bk_gpio_register_isr((gpio_id_t)gpio_num, armino_gpio_isr_trampoline);
#endif
    return ESP_OK;
}

esp_err_t gpio_isr_handler_remove(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].isr_fn = NULL;
    s_gpios[gpio_num].isr_arg = NULL;
    gpio_unlock(st);
#if BK_OF_TARGET_ARMINO
    (void)bk_gpio_register_isr((gpio_id_t)gpio_num, NULL);
#endif
    return ESP_OK;
}

esp_err_t gpio_hold_en(gpio_num_t gpio_num)
{
    return GPIO_IS_VALID_GPIO(gpio_num) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t gpio_hold_dis(gpio_num_t gpio_num)
{
    return GPIO_IS_VALID_GPIO(gpio_num) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_sleep_enable_gpio_wakeup(void)
{
    return ESP_OK;
}

bool esp_sleep_is_valid_wakeup_gpio(int gpio_num)
{
    return GPIO_IS_VALID_GPIO(gpio_num);
}

esp_err_t esp_sleep_enable_ext1_wakeup_io(uint64_t io_mask, esp_sleep_ext1_wakeup_mode_t level_mode)
{
    (void)io_mask;
    (void)level_mode;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t esp_sleep_disable_ext1_wakeup_io(uint64_t io_mask)
{
    (void)io_mask;
    return ESP_OK;
}

/* Host simulation helpers */
esp_err_t bk_esp_gpio_set_mock_level(gpio_num_t gpio_num, int level)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    s_gpios[gpio_num].level = level ? 1 : 0;
    gpio_unlock(st);
    return ESP_OK;
}

int bk_esp_gpio_get_mock_level(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return 0;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    int lvl = s_gpios[gpio_num].level;
    gpio_unlock(st);
    return lvl;
}

esp_err_t bk_esp_gpio_trigger_mock_isr(gpio_num_t gpio_num)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_gpio_lock_state_t st = gpio_lock();
    gpio_isr_t fn = s_gpios[gpio_num].isr_fn;
    void *arg = s_gpios[gpio_num].isr_arg;
    bool en = s_gpios[gpio_num].intr_enabled;
    gpio_unlock(st);
    if (fn == NULL || !en) {
        return ESP_ERR_INVALID_STATE;
    }
    fn(arg);
    return ESP_OK;
}

void bk_esp_gpio_reset_mocks(void)
{
    bk_esp_gpio_lock_state_t st = gpio_lock();
    memset(s_gpios, 0, sizeof(s_gpios));
    s_isr_service_installed = false;
    gpio_unlock(st);
}
