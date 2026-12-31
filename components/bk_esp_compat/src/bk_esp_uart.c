/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ESP-IDF v5 driver/uart.h compatibility shim for bk_esp_compat.
 * - On Armino targets (BK_OF_TARGET_ARMINO): maps to bk_uart_* with a background
 *   RX reader feeding ring-buffer + uart_event_t queue, software GPIO DE/RE control
 *   for RS485 half-duplex, and 11-bit-safe TX completion delay compensation.
 * - On Host targets: thread-safe ring buffer + uart_event_t queue with optional
 *   virtual cross-wired port pairs (bk_esp_uart_connect_mock_pair) for end-to-end
 *   protocol testing (e.g. espressif/esp-modbus Master <-> Slave).
 */
#include "bk_err.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#if BK_OF_TARGET_ARMINO
#include <common/bk_include.h>
#define uart_config_t      bk_armino_uart_config_t
#define uart_parity_t      bk_armino_uart_parity_t
#define uart_stop_bits_t   bk_armino_uart_stop_bits_t
#define uart_data_bits_t   bk_armino_uart_data_bits_t
#define uart_flow_control_t bk_armino_uart_flow_control_t
#define UART_DATA_5_BITS   BK_ARMINO_UART_DATA_5_BITS
#define UART_DATA_6_BITS   BK_ARMINO_UART_DATA_6_BITS
#define UART_DATA_7_BITS   BK_ARMINO_UART_DATA_7_BITS
#define UART_DATA_8_BITS   BK_ARMINO_UART_DATA_8_BITS
#define UART_PARITY_NONE   BK_ARMINO_UART_PARITY_NONE
#define UART_PARITY_ODD    BK_ARMINO_UART_PARITY_ODD
#define UART_PARITY_EVEN   BK_ARMINO_UART_PARITY_EVEN
#define UART_STOP_BITS_1   BK_ARMINO_UART_STOP_BITS_1
#define UART_STOP_BITS_2   BK_ARMINO_UART_STOP_BITS_2
#define UART_MODE_UART     BK_ARMINO_UART_MODE_UART
#include <driver/uart.h>
#undef UART_MODE_UART
#undef UART_STOP_BITS_2
#undef UART_STOP_BITS_1
#undef UART_PARITY_EVEN
#undef UART_PARITY_ODD
#undef UART_PARITY_NONE
#undef UART_DATA_8_BITS
#undef UART_DATA_7_BITS
#undef UART_DATA_6_BITS
#undef UART_DATA_5_BITS
#undef uart_flow_control_t
#undef uart_data_bits_t
#undef uart_stop_bits_t
#undef uart_parity_t
#undef uart_config_t
#endif

#include "../include_esp_idf/driver/gpio.h"
#include "../include_esp_idf/driver/uart.h"

#include <stdatomic.h>
#include <limits.h>
#include <string.h>

#define BK_ESP_UART_DEFAULT_RX_BUF 512U

typedef struct {
    bool configured;
    bool installed;
    uart_config_t cfg;
    uart_mode_t mode;
    int tx_pin;
    int rx_pin;
    int rts_pin;
    int cts_pin;
    uint8_t rx_tout_thresh;
    bool always_rx_timeout;
    int rx_full_thresh;

    uint8_t *rx_buf;
    size_t rx_cap;
    size_t rx_head;
    size_t rx_tail;
    size_t rx_count;
    bk_port_mutex_t lock;
    bk_port_sem_t rx_sem;

    QueueHandle_t event_queue;
    bool owns_event_queue;

    int mock_peer;

#if BK_OF_TARGET_ARMINO
    _Atomic bool rx_task_stop;
    bk_port_thread_t rx_thread;
    bool rx_thread_running;
#endif
} bk_esp_uart_slot_t;

static bk_esp_uart_slot_t s_uarts[UART_NUM_MAX];
static bool s_uarts_initialized = false;

static void ensure_uart_slots_init(void)
{
    if (s_uarts_initialized) {
        return;
    }
    for (int i = 0; i < (int)UART_NUM_MAX; ++i) {
        memset(&s_uarts[i], 0, sizeof(s_uarts[i]));
        s_uarts[i].tx_pin = UART_PIN_NO_CHANGE;
        s_uarts[i].rx_pin = UART_PIN_NO_CHANGE;
        s_uarts[i].rts_pin = UART_PIN_NO_CHANGE;
        s_uarts[i].cts_pin = UART_PIN_NO_CHANGE;
        s_uarts[i].mock_peer = -1;
        s_uarts[i].cfg.baud_rate = 115200;
        s_uarts[i].cfg.data_bits = UART_DATA_8_BITS;
        s_uarts[i].cfg.parity = UART_PARITY_DISABLE;
        s_uarts[i].cfg.stop_bits = UART_STOP_BITS_1;
    }
    s_uarts_initialized = true;
}

static inline bool uart_port_valid(uart_port_t port)
{
    return (port >= UART_NUM_0 && port < UART_NUM_MAX);
}

static inline uint32_t uart_ticks_to_ms(TickType_t ticks)
{
    if (ticks == portMAX_DELAY) {
        return UINT32_MAX;
    }
    uint64_t ms = ((uint64_t)ticks * 1000ULL) / (uint64_t)configTICK_RATE_HZ;
    if (ticks > 0U && ms == 0ULL) {
        return 1U;
    }
    return (ms > UINT32_MAX) ? UINT32_MAX : (uint32_t)ms;
}

static size_t ring_push_locked(bk_esp_uart_slot_t *u, const uint8_t *data, size_t len)
{
    if (u->rx_buf == NULL || u->rx_cap == 0U || data == NULL || len == 0U) {
        return 0U;
    }
    size_t pushed = 0U;
    while (pushed < len && u->rx_count < u->rx_cap) {
        u->rx_buf[u->rx_tail] = data[pushed++];
        u->rx_tail = (u->rx_tail + 1U) % u->rx_cap;
        u->rx_count++;
    }
    return pushed;
}

static size_t ring_pop_locked(bk_esp_uart_slot_t *u, uint8_t *out, size_t len)
{
    if (u->rx_buf == NULL || u->rx_cap == 0U || out == NULL || len == 0U) {
        return 0U;
    }
    size_t popped = 0U;
    while (popped < len && u->rx_count > 0U) {
        out[popped++] = u->rx_buf[u->rx_head];
        u->rx_head = (u->rx_head + 1U) % u->rx_cap;
        u->rx_count--;
    }
    return popped;
}

static void uart_push_rx_and_notify(bk_esp_uart_slot_t *dst,
                                    const uint8_t *data,
                                    size_t len,
                                    bool timeout_flag)
{
    if (dst == NULL || !dst->installed || data == NULL || len == 0U) {
        return;
    }
    (void)bk_port_mutex_lock(dst->lock, UINT32_MAX);
    size_t pushed = ring_push_locked(dst, data, len);
    bool overflow = (pushed < len);
    QueueHandle_t q = dst->event_queue;
    (void)bk_port_mutex_unlock(dst->lock);

    if (pushed > 0U) {
        (void)bk_port_sem_give(dst->rx_sem);
        if (q != NULL) {
            uart_event_t ev = {
                .type = UART_DATA,
                .size = pushed,
                .timeout_flag = timeout_flag,
            };
            (void)xQueueSend(q, &ev, 0U);
        }
    }
    if (overflow && q != NULL) {
        uart_event_t ovf = {
            .type = UART_BUFFER_FULL,
            .size = 0U,
            .timeout_flag = false,
        };
        (void)xQueueSend(q, &ovf, 0U);
    }
}

static void uart_rs485_set_tx(bk_esp_uart_slot_t *u, bool tx_enable)
{
    if (u->mode == UART_MODE_RS485_HALF_DUPLEX && u->rts_pin >= 0) {
        (void)gpio_set_level((gpio_num_t)u->rts_pin, tx_enable ? 1U : 0U);
    }
}

#if BK_OF_TARGET_ARMINO
static uint32_t uart_char_bits(const uart_config_t *cfg)
{
    uint32_t bits = 1U; /* start bit */
    switch (cfg->data_bits) {
    case UART_DATA_5_BITS: bits += 5U; break;
    case UART_DATA_6_BITS: bits += 6U; break;
    case UART_DATA_7_BITS: bits += 7U; break;
    default:               bits += 8U; break;
    }
    if (cfg->parity != UART_PARITY_DISABLE) {
        bits += 1U;
    }
    bits += (cfg->stop_bits == UART_STOP_BITS_2) ? 2U : 1U;
    return bits;
}

static void armino_uart_apply_hw(uart_port_t uart_num, const uart_config_t *cfg)
{
    bk_armino_uart_config_t bk_cfg;
    memset(&bk_cfg, 0, sizeof(bk_cfg));
    bk_cfg.baud_rate = (cfg->baud_rate > 0) ? (uint32_t)cfg->baud_rate : 115200U;
    switch (cfg->data_bits) {
    case UART_DATA_5_BITS: bk_cfg.data_bits = BK_ARMINO_UART_DATA_5_BITS; break;
    case UART_DATA_6_BITS: bk_cfg.data_bits = BK_ARMINO_UART_DATA_6_BITS; break;
    case UART_DATA_7_BITS: bk_cfg.data_bits = BK_ARMINO_UART_DATA_7_BITS; break;
    default:               bk_cfg.data_bits = BK_ARMINO_UART_DATA_8_BITS; break;
    }
    switch (cfg->parity) {
    case UART_PARITY_EVEN: bk_cfg.parity = BK_ARMINO_UART_PARITY_EVEN; break;
    case UART_PARITY_ODD:  bk_cfg.parity = BK_ARMINO_UART_PARITY_ODD; break;
    default:               bk_cfg.parity = BK_ARMINO_UART_PARITY_NONE; break;
    }
    bk_cfg.stop_bits = (cfg->stop_bits == UART_STOP_BITS_2)
                           ? BK_ARMINO_UART_STOP_BITS_2
                           : BK_ARMINO_UART_STOP_BITS_1;
    bk_cfg.flow_ctrl = (cfg->flow_ctrl == UART_HW_FLOWCTRL_CTS_RTS)
                           ? UART_FLOWCTRL_CTS_RTS
                           : UART_FLOWCTRL_DISABLE;
    bk_cfg.src_clk = UART_SCLK_XTAL_26M;
    (void)bk_uart_init((uart_id_t)uart_num, &bk_cfg);
    (void)bk_uart_set_rx_timeout((uart_id_t)uart_num, UART_RX_STOP_DETECT_TIME_32_BITS);
}

static void armino_uart_rx_thread(void *arg)
{
    uart_port_t port = (uart_port_t)(intptr_t)arg;
    bk_esp_uart_slot_t *u = &s_uarts[port];
    uint8_t tmp[64];
    bool pending_frame = false;

    while (!atomic_load(&u->rx_task_stop)) {
        int n = bk_uart_read_bytes((uart_id_t)port, tmp, sizeof(tmp), 5U);
        if (n > 0) {
            uart_push_rx_and_notify(u, tmp, (size_t)n, false);
            pending_frame = true;
        } else if (pending_frame) {
            pending_frame = false;
            (void)bk_port_mutex_lock(u->lock, UINT32_MAX);
            size_t total = u->rx_count;
            QueueHandle_t q = u->event_queue;
            (void)bk_port_mutex_unlock(u->lock);
            if (total > 0U && q != NULL) {
                uart_event_t ev = {
                    .type = UART_DATA,
                    .size = total,
                    .timeout_flag = true,
                };
                (void)xQueueSend(q, &ev, 0U);
            }
        }
    }
}
#endif

esp_err_t uart_param_config(uart_port_t uart_num, const uart_config_t *uart_config)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || uart_config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    u->cfg = *uart_config;
    u->configured = true;
#if BK_OF_TARGET_ARMINO
    if (u->installed) {
        armino_uart_apply_hw(uart_num, &u->cfg);
    }
#endif
    return ESP_OK;
}

esp_err_t uart_set_pin(uart_port_t uart_num, int tx_io_num, int rx_io_num, int rts_io_num, int cts_io_num)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    if (tx_io_num != UART_PIN_NO_CHANGE) u->tx_pin = tx_io_num;
    if (rx_io_num != UART_PIN_NO_CHANGE) u->rx_pin = rx_io_num;
    if (rts_io_num != UART_PIN_NO_CHANGE) {
        u->rts_pin = rts_io_num;
        if (u->mode == UART_MODE_RS485_HALF_DUPLEX && u->rts_pin >= 0) {
            (void)gpio_set_direction((gpio_num_t)u->rts_pin, GPIO_MODE_OUTPUT);
            (void)gpio_set_level((gpio_num_t)u->rts_pin, 0U);
        }
    }
    if (cts_io_num != UART_PIN_NO_CHANGE) u->cts_pin = cts_io_num;
    return ESP_OK;
}

esp_err_t uart_set_mode(uart_port_t uart_num, uart_mode_t mode)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    u->mode = mode;
    if (mode == UART_MODE_RS485_HALF_DUPLEX && u->rts_pin >= 0) {
        (void)gpio_set_direction((gpio_num_t)u->rts_pin, GPIO_MODE_OUTPUT);
        (void)gpio_set_level((gpio_num_t)u->rts_pin, 0U);
    }
    return ESP_OK;
}

esp_err_t uart_set_baudrate(uart_port_t uart_num, uint32_t baudrate)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || baudrate == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    s_uarts[uart_num].cfg.baud_rate = (int)baudrate;
#if BK_OF_TARGET_ARMINO
    if (s_uarts[uart_num].installed) {
        (void)bk_uart_set_baud_rate((uart_id_t)uart_num, baudrate);
    }
#endif
    return ESP_OK;
}

esp_err_t uart_get_baudrate(uart_port_t uart_num, uint32_t *baudrate)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || baudrate == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *baudrate = (uint32_t)s_uarts[uart_num].cfg.baud_rate;
    return ESP_OK;
}

esp_err_t uart_driver_install(uart_port_t uart_num,
                              int rx_buffer_size,
                              int tx_buffer_size,
                              int queue_size,
                              QueueHandle_t *uart_queue,
                              int intr_alloc_flags)
{
    (void)tx_buffer_size;
    (void)intr_alloc_flags;
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || rx_buffer_size <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    if (u->installed) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t cap = (size_t)rx_buffer_size;
    if (cap < BK_ESP_UART_DEFAULT_RX_BUF) {
        cap = BK_ESP_UART_DEFAULT_RX_BUF;
    }
    u->rx_buf = (uint8_t *)bk_port_calloc(1, cap, BK_MEM_CAP_DEFAULT, "esp_uart_rx");
    if (u->rx_buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    u->rx_cap = cap;
    u->rx_head = 0U;
    u->rx_tail = 0U;
    u->rx_count = 0U;

    if (bk_port_mutex_create(false, &u->lock) != BK_OK ||
        bk_port_sem_create((uint32_t)INT_MAX, 0U, &u->rx_sem) != BK_OK) {
        if (u->rx_sem != NULL) bk_port_sem_destroy(u->rx_sem);
        if (u->lock != NULL) bk_port_mutex_destroy(u->lock);
        bk_port_free(u->rx_buf);
        u->rx_buf = NULL;
        u->rx_sem = NULL;
        u->lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    u->event_queue = NULL;
    u->owns_event_queue = false;
    if (queue_size > 0 && uart_queue != NULL) {
        u->event_queue = xQueueCreate((UBaseType_t)queue_size, sizeof(uart_event_t));
        if (u->event_queue == NULL) {
            bk_port_sem_destroy(u->rx_sem);
            bk_port_mutex_destroy(u->lock);
            bk_port_free(u->rx_buf);
            u->rx_buf = NULL;
            u->rx_sem = NULL;
            u->lock = NULL;
            return ESP_ERR_NO_MEM;
        }
        u->owns_event_queue = true;
        *uart_queue = u->event_queue;
    } else if (uart_queue != NULL) {
        *uart_queue = NULL;
    }

    u->installed = true;

#if BK_OF_TARGET_ARMINO
    armino_uart_apply_hw(uart_num, &u->cfg);
    atomic_store(&u->rx_task_stop, false);
    if (bk_port_thread_create("esp_uart_rx", 2048U, armino_uart_rx_thread,
                              (void *)(intptr_t)uart_num, &u->rx_thread) == BK_OK) {
        u->rx_thread_running = true;
    }
#endif
    return ESP_OK;
}

esp_err_t uart_driver_delete(uart_port_t uart_num)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    if (!u->installed) {
        return ESP_OK;
    }

#if BK_OF_TARGET_ARMINO
    if (u->rx_thread_running) {
        atomic_store(&u->rx_task_stop, true);
        (void)bk_port_thread_join(u->rx_thread);
        u->rx_thread_running = false;
    }
    (void)bk_uart_deinit((uart_id_t)uart_num);
#endif

    u->installed = false;
    if (u->owns_event_queue && u->event_queue != NULL) {
        vQueueDelete(u->event_queue);
    }
    u->event_queue = NULL;
    u->owns_event_queue = false;

    if (u->rx_sem != NULL) {
        bk_port_sem_destroy(u->rx_sem);
        u->rx_sem = NULL;
    }
    if (u->lock != NULL) {
        bk_port_mutex_destroy(u->lock);
        u->lock = NULL;
    }
    if (u->rx_buf != NULL) {
        bk_port_free(u->rx_buf);
        u->rx_buf = NULL;
    }
    u->rx_cap = 0U;
    u->rx_head = 0U;
    u->rx_tail = 0U;
    u->rx_count = 0U;
    return ESP_OK;
}

bool uart_is_driver_installed(uart_port_t uart_num)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return false;
    }
    return s_uarts[uart_num].installed;
}

int uart_write_bytes(uart_port_t uart_num, const void *src, size_t size)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || src == NULL || !s_uarts[uart_num].installed) {
        return -1;
    }
    if (size == 0U) {
        return 0;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    uart_rs485_set_tx(u, true);

#if BK_OF_TARGET_ARMINO
    if (bk_uart_write_bytes((uart_id_t)uart_num, src, (uint32_t)size) != BK_OK) {
        uart_rs485_set_tx(u, false);
        return -1;
    }
#else
    int peer = u->mock_peer;
    if (peer >= 0 && peer < (int)UART_NUM_MAX && s_uarts[peer].installed) {
        uart_push_rx_and_notify(&s_uarts[peer], (const uint8_t *)src, size, true);
    }
#endif
    return (int)size;
}

int uart_read_bytes(uart_port_t uart_num, void *buf, uint32_t length, TickType_t ticks_to_wait)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || buf == NULL || !s_uarts[uart_num].installed) {
        return -1;
    }
    if (length == 0U) {
        return 0;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    uint8_t *out = (uint8_t *)buf;
    uint32_t total = 0U;
    uint32_t timeout_ms = uart_ticks_to_ms(ticks_to_wait);
    uint64_t start_ms = bk_port_get_time_ms();

    while (total < length) {
        (void)bk_port_mutex_lock(u->lock, UINT32_MAX);
        size_t got = ring_pop_locked(u, out + total, length - total);
        (void)bk_port_mutex_unlock(u->lock);
        total += (uint32_t)got;

        if (total >= length || timeout_ms == 0U) {
            break;
        }
        uint32_t wait_ms = timeout_ms;
        if (timeout_ms != UINT32_MAX) {
            uint64_t elapsed = bk_port_get_time_ms() - start_ms;
            if (elapsed >= timeout_ms) {
                break;
            }
            wait_ms = (uint32_t)(timeout_ms - elapsed);
        }
        if (bk_port_sem_take(u->rx_sem, wait_ms) != BK_OK) {
            break;
        }
    }
    return (int)total;
}

esp_err_t uart_wait_tx_done(uart_port_t uart_num, TickType_t ticks_to_wait)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || !s_uarts[uart_num].installed) {
        return ESP_ERR_INVALID_STATE;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    uint32_t timeout_ms = uart_ticks_to_ms(ticks_to_wait);
    (void)timeout_ms;

#if BK_OF_TARGET_ARMINO
    uint64_t start_ms = bk_port_get_time_ms();
    while (!bk_uart_is_tx_over((uart_id_t)uart_num)) {
        if (timeout_ms != UINT32_MAX && (bk_port_get_time_ms() - start_ms) >= timeout_ms) {
            uart_rs485_set_tx(u, false);
            return ESP_ERR_TIMEOUT;
        }
        bk_port_sleep_ms(1U);
    }
    /*
     * Compensate for TX shift register drain (bk_uart_is_tx_over only checks TX FIFO empty).
     * Modbus RTU uses 11-bit frames (8E1/8N2); wait >= 2 character times before releasing RS485 DE.
     */
    uint32_t baud = (u->cfg.baud_rate > 0) ? (uint32_t)u->cfg.baud_rate : 115200U;
    uint32_t bits = uart_char_bits(&u->cfg);
    uint32_t guard_ms = (uint32_t)(((uint64_t)bits * 2ULL * 1000ULL + baud - 1ULL) / baud);
    if (guard_ms == 0U) {
        guard_ms = 1U;
    }
    bk_port_sleep_ms(guard_ms);
#endif

    uart_rs485_set_tx(u, false);
    return ESP_OK;
}

esp_err_t uart_flush_input(uart_port_t uart_num)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || !s_uarts[uart_num].installed) {
        return ESP_ERR_INVALID_STATE;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    (void)bk_port_mutex_lock(u->lock, UINT32_MAX);
    u->rx_head = 0U;
    u->rx_tail = 0U;
    u->rx_count = 0U;
    (void)bk_port_mutex_unlock(u->lock);
    while (bk_port_sem_take(u->rx_sem, 0U) == BK_OK) {
    }
    return ESP_OK;
}

esp_err_t uart_flush(uart_port_t uart_num)
{
    return uart_flush_input(uart_num);
}

esp_err_t uart_get_buffered_data_len(uart_port_t uart_num, size_t *size)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || size == NULL || !s_uarts[uart_num].installed) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_uart_slot_t *u = &s_uarts[uart_num];
    (void)bk_port_mutex_lock(u->lock, UINT32_MAX);
    *size = u->rx_count;
    (void)bk_port_mutex_unlock(u->lock);
    return ESP_OK;
}

esp_err_t uart_set_rx_timeout(uart_port_t uart_num, const uint8_t tout_thresh)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_uarts[uart_num].rx_tout_thresh = tout_thresh;
#if BK_OF_TARGET_ARMINO
    if (s_uarts[uart_num].installed) {
        (void)bk_uart_set_rx_timeout((uart_id_t)uart_num, UART_RX_STOP_DETECT_TIME_32_BITS);
    }
#endif
    return ESP_OK;
}

esp_err_t uart_set_always_rx_timeout(uart_port_t uart_num, bool always_rx_timeout)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num)) {
        return ESP_ERR_INVALID_ARG;
    }
    s_uarts[uart_num].always_rx_timeout = always_rx_timeout;
    return ESP_OK;
}

esp_err_t uart_set_rx_full_threshold(uart_port_t uart_num, int threshold)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(uart_num) || threshold < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    s_uarts[uart_num].rx_full_thresh = threshold;
#if BK_OF_TARGET_ARMINO
    if (s_uarts[uart_num].installed && threshold <= 255) {
        (void)bk_uart_set_rx_full_threshold((uart_id_t)uart_num, (uint8_t)threshold);
    }
#endif
    return ESP_OK;
}

/* ============================================================================
 * Host simulation / mock wiring helpers
 * ============================================================================ */

esp_err_t bk_esp_uart_connect_mock_pair(uart_port_t port_a, uart_port_t port_b)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(port_a) || !uart_port_valid(port_b) || port_a == port_b) {
        return ESP_ERR_INVALID_ARG;
    }
    s_uarts[port_a].mock_peer = (int)port_b;
    s_uarts[port_b].mock_peer = (int)port_a;
    return ESP_OK;
}

esp_err_t bk_esp_uart_disconnect_mock_pair(uart_port_t port)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(port)) {
        return ESP_ERR_INVALID_ARG;
    }
    int peer = s_uarts[port].mock_peer;
    s_uarts[port].mock_peer = -1;
    if (peer >= 0 && peer < (int)UART_NUM_MAX && s_uarts[peer].mock_peer == (int)port) {
        s_uarts[peer].mock_peer = -1;
    }
    return ESP_OK;
}

esp_err_t bk_esp_uart_mock_inject_rx(uart_port_t port,
                                     const uint8_t *data,
                                     size_t len,
                                     bool timeout_flag)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(port) || !s_uarts[port].installed || data == NULL || len == 0U) {
        return ESP_ERR_INVALID_ARG;
    }
    uart_push_rx_and_notify(&s_uarts[port], data, len, timeout_flag);
    return ESP_OK;
}

esp_err_t bk_esp_uart_mock_inject_event(uart_port_t port, uart_event_type_t type)
{
    ensure_uart_slots_init();
    if (!uart_port_valid(port) || !s_uarts[port].installed || s_uarts[port].event_queue == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uart_event_t ev = {
        .type = type,
        .size = 0U,
        .timeout_flag = false,
    };
    return (xQueueSend(s_uarts[port].event_queue, &ev, 0U) == pdTRUE) ? ESP_OK : ESP_ERR_NO_MEM;
}

void bk_esp_uart_clear_mocks(void)
{
    ensure_uart_slots_init();
    for (int i = 0; i < (int)UART_NUM_MAX; ++i) {
        s_uarts[i].mock_peer = -1;
    }
}
