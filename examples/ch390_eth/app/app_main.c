/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_private/bk_init.h"
#include <bk_private/bk_cli.h>
#include <components/log.h>
#include <components/system.h>
#include <os/os.h>

#include "bk_ch390.h"
#include "board_pins.h"

#if !defined(BOARD_CH390_SPI_ID) || !defined(BOARD_CH390_SPI_CS_GPIO) || \
    !defined(BOARD_CH390_INT_GPIO) || !defined(BOARD_CH390_RST_GPIO) || \
    !defined(BOARD_CH390_SPI_CLOCK_HZ)
#error "Board has no CH390 wiring; add BOARD_CH390_* to pins.h before enabling this example"
#endif

#define TAG "ch390_eth"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

extern void net_ipv4stack_init(void);

static const bk_ch390_config_t s_ch390_config = {
    .spi_id = BOARD_CH390_SPI_ID,
    .cs_gpio = BOARD_CH390_SPI_CS_GPIO,
    .int_gpio = BOARD_CH390_INT_GPIO,
    .rst_gpio = BOARD_CH390_RST_GPIO,
    .clock_hz = BOARD_CH390_SPI_CLOCK_HZ,
    .default_route = true,
};

static beken_mutex_t s_lifecycle_lock;
static bool s_driver_ready;

static void ch390_lock(void)
{
    if (s_lifecycle_lock)
        rtos_lock_mutex(&s_lifecycle_lock);
}

static void ch390_unlock(void)
{
    if (s_lifecycle_lock)
        rtos_unlock_mutex(&s_lifecycle_lock);
}

static void ch390_info_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;

    ch390_lock();
    bk_ch390_status_t st = {0};
    bk_err_t ret = bk_ch390_get_status(&st);
    if (ret != BK_OK) {
        LOGE("ch390 get status failed: %d\r\n", ret);
        ch390_unlock();
        return;
    }
    LOGI("ch390 init=%s link=%s io_error=%d io_errors=%u rx=%u tx=%u irq=%u rx_drop=%u tx_drop=%u\r\n",
         st.initialized ? "yes" : "no",
         st.link_up ? "up" : "down",
         st.io_error,
         (unsigned)st.io_error_count,
         (unsigned)st.rx_packet_count,
         (unsigned)st.tx_packet_count,
         (unsigned)st.irq_count,
         (unsigned)st.rx_drop_count,
         (unsigned)st.tx_drop_count);
    if (st.initialized) {
        uint8_t mac[6] = {0};
        ret = bk_ch390_get_mac(mac);
        if (ret == BK_OK) {
            LOGI("ch390 mac=%02x:%02x:%02x:%02x:%02x:%02x\r\n",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        } else {
            LOGE("ch390 get mac failed: %d\r\n", ret);
        }
    }
    ch390_unlock();
}

static void ch390_reinit_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;

    ch390_lock();
    bk_err_t ret = bk_ch390_deinit();
    if (ret != BK_OK) {
        LOGE("ch390 deinit failed, reinit aborted: %d\r\n", ret);
        ch390_unlock();
        return;
    }
    s_driver_ready = false;
    ret = bk_ch390_init(&s_ch390_config);
    if (ret != BK_OK)
        LOGE("ch390 init failed: %d\r\n", ret);
    else
        s_driver_ready = true;
    ch390_unlock();
}

static const struct cli_command s_ch390_cmds[] = {
    {"ch390_info", "print CH390 status and counters", ch390_info_cmd},
    {"ch390_reinit", "deinitialize and reinitialize CH390", ch390_reinit_cmd},
};

static void ch390_eth_task(void *arg)
{
    (void)arg;

    net_ipv4stack_init();

    if (rtos_init_mutex(&s_lifecycle_lock) != BK_OK) {
        LOGE("create lifecycle lock failed\r\n");
        goto out;
    }
    bk_err_t ret = cli_register_commands(s_ch390_cmds, sizeof(s_ch390_cmds) / sizeof(s_ch390_cmds[0]));
    if (ret != BK_OK) {
        LOGE("register CLI failed: %d\r\n", ret);
        goto out;
    }

    for (unsigned attempt = 1; attempt <= 3; ++attempt) {
        ch390_lock();
        if (s_driver_ready) {
            ret = BK_OK;
        } else {
            ret = bk_ch390_init(&s_ch390_config);
            if (ret == BK_OK)
                s_driver_ready = true;
        }
        ch390_unlock();
        if (ret == BK_OK) {
            LOGI("PASS: example ch390_eth target startup complete (waiting for link/IP)\r\n");
            goto out;
        }
        LOGE("CH390 init failed (attempt %u/3): %d\r\n", attempt, ret);
        if (attempt < 3)
            rtos_delay_milliseconds(500);
    }
    LOGE("CH390 not initialized; use ch390_info / ch390_reinit\r\n");

out:
    rtos_delete_thread(NULL);
}

int main(void)
{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_DEFAULT_WORKER_PRIORITY, "ch390_eth",
                           (beken_thread_function_t)ch390_eth_task, 8192, NULL) != BK_OK) {
        LOGE("create ch390_eth task failed\r\n");
        return -1;
    }
    return 0;
}
