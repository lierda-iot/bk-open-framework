/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Target BK7259 AirPlay IPv6 Link-Local RTSP Server + I2C Touch Probe.
 */
#include "bk_carplay_airplay.h"
#include "bk_carplay_display.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <string.h>

bool bk_cp_boot_claim(uint32_t *running)
{
    if (running == NULL) {
        return false;
    }
    uint32_t expected = 0U;
    return __atomic_compare_exchange_n(running, &expected, 1U, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

void bk_cp_boot_release(uint32_t *running)
{
    if (running != NULL) {
        __atomic_store_n(running, 0U, __ATOMIC_RELEASE);
    }
}

bool bk_cp_boot_stop_allowed(uint32_t running)
{
    return running == 0U;
}

bool bk_cp_diag_rtsp_idle(uint64_t last_activity_ms, uint64_t now_ms, uint32_t limit_ms)
{
    if (limit_ms == 0U) {
        return false;
    }
    return (now_ms - last_activity_ms) >= (uint64_t)limit_ms;
}

#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY

#include <stdio.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <driver/i2c_types.h>
#include <os/os.h>
#include <sw_i2c.h>
#include "gpio_driver.h"

#include "airplay_control_port.h"

#include "lwip/inet.h"
#include "lwip/ip6_addr.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"

#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
#ifndef BOARD_TP_I2C_SCL_GPIO
#define BOARD_TP_I2C_SCL_GPIO 0
#endif
#ifndef BOARD_TP_I2C_SDA_GPIO
#define BOARD_TP_I2C_SDA_GPIO 1
#endif
#ifndef BOARD_TP_RST_GPIO
#define BOARD_TP_RST_GPIO 5
#endif
#ifndef BOARD_TP_INT_GPIO
#define BOARD_TP_INT_GPIO 6
#endif

/* Matches AIRPLAY_MAIN_DISPLAY_UUID trailing id / DiPlay short uuid. */
#define CP_TOUCH_HID_UID           0x2a2a2a2aU
/* BK inverted prio 2 => native FreeRTOS prio 7 (matches tcpip, above airplay_screen(5)
 * and cp_video_dec(6) so touch samples are not starved during heavy video/swipe bursts). */
#define CP_TOUCH_THREAD_PRIO       2U
#define CP_TOUCH_ACTIVE_POLL_MS    10U
#define CP_TOUCH_IDLE_POLL_MS      100U
#define CP_TOUCH_IDLE_RELEASE_MS   50U
#define CP_TOUCH_STACK_BYTES       4096U
#define CP_GT911_MODULE_SW1_REG    0x804DU
#define CP_GT911_REFRESH_REG       0x8056U
#define CP_GT911_PRODUCT_ID_REG    0x8140U
#define CP_GT911_PRODUCT_ID_CODE   0x00313139U /* "911" */
#define CP_GT911_STATUS_REG        0x814EU
#define CP_GT911_POINT1_REG        0x814FU
/* 7-bit addr after INT=high reset (SDK widgets_v9): 0x28>>1 */
#define CP_GT911_ADDR_14           0x14U
#define CP_GT911_ADDR_5D           0x5DU

extern struct netif g_cdc_ncm_netif;

#define AP_TAG "cp_airplay"
#define AP_LOGI(...) BK_LOGI(AP_TAG, ##__VA_ARGS__)
#define AP_LOGW(...) BK_LOGW(AP_TAG, ##__VA_ARGS__)
#define AP_LOGE(...) BK_LOGE(AP_TAG, ##__VA_ARGS__)

#define CP_DIAG_RTSP_IDLE_MS 30000U

static uint32_t s_ap_claim;

static struct {
    volatile bool running;
    volatile bool stop_req;
    int listen_fd;
    uint16_t bound_port;
    uint32_t connections;
    uint32_t requests;
    beken_thread_t thread;
} s_ap = { .listen_fd = -1 };

static void handle_rtsp_client(int cfd)
{
    uint8_t *rx = (uint8_t *)bk_port_malloc(4096U, BK_MEM_CAP_PSRAM, "cp_rtsp_rx");
    char *tx = (char *)bk_port_malloc(512U, BK_MEM_CAP_PSRAM, "cp_rtsp_tx");
    if (rx == NULL || tx == NULL) {
        if (rx) bk_port_free(rx);
        if (tx) bk_port_free(tx);
        return;
    }

    size_t used = 0U;
    uint64_t last_ms = bk_port_get_time_ms();
    while (!s_ap.stop_req) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(cfd, &rfds);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 250000 };
        int sel = lwip_select(cfd + 1, &rfds, NULL, NULL, &tv);
        if (sel < 0) {
            break;
        }
        if (sel == 0) {
            if (bk_cp_diag_rtsp_idle(last_ms, bk_port_get_time_ms(), CP_DIAG_RTSP_IDLE_MS)) {
                break;
            }
            continue;
        }
        if (used >= 4096U) {
            break;
        }
        int n = lwip_recv(cfd, rx + used, 4096U - used, 0);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
        last_ms = bk_port_get_time_ms();

        while (used > 0U) {
            bk_cp_rtsp_req_t req;
            int pr = bk_cp_rtsp_parse_request(rx, used, &req);
            if (pr == 0) {
                break;
            }
            if (pr < 0) {
                used = 0U;
                break;
            }
            s_ap.requests++;
            AP_LOGI("RTSP_RX %s %s CSeq=%u len=%u\r\n",
                    req.method, req.uri, (unsigned)req.cseq, (unsigned)req.content_length);

            int code = 200;
            const char *reason = "OK";
            if (strcmp(req.uri, "/pair-setup") == 0 || strcmp(req.uri, "/pair-verify") == 0) {
                code = 403;
                reason = "Forbidden";
            }
            size_t tlen = bk_cp_rtsp_format_response(tx, 512U, code, reason, req.cseq, NULL, 0U);
            if (tlen > 0U) {
                (void)lwip_send(cfd, tx, tlen, 0);
            }
            if (strcmp(req.method, "TEARDOWN") == 0) {
                used = 0U;
                goto done;
            }
            if (used > req.total_len) {
                memmove(rx, rx + req.total_len, used - req.total_len);
                used -= req.total_len;
            } else {
                used = 0U;
            }
        }
    }

done:
    bk_port_free(rx);
    bk_port_free(tx);
}

static void airplay_server_task(void *arg)
{
    uint16_t req_port = (uint16_t)(uintptr_t)arg;
    int fd = lwip_socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        AP_LOGE("lwip_socket(AF_INET6) failed\r\n");
        goto exit_task;
    }

    int opt = 1;
    (void)lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in6 addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(req_port);
    addr.sin6_addr = in6addr_any;

    if (lwip_bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        lwip_listen(fd, 2) != 0) {
        AP_LOGE("IPv6 RTSP bind/listen port=%u failed\r\n", (unsigned)req_port);
        lwip_close(fd);
        goto exit_task;
    }

    struct sockaddr_in6 bound;
    socklen_t blen = sizeof(bound);
    if (lwip_getsockname(fd, (struct sockaddr *)&bound, &blen) == 0) {
        s_ap.bound_port = ntohs(bound.sin6_port);
    } else {
        s_ap.bound_port = req_port;
    }
    s_ap.listen_fd = fd;
    s_ap.running = true;
    AP_LOGI("AirPlay IPv6 RTSP server listening on [::]:%u\r\n", (unsigned)s_ap.bound_port);

    while (!s_ap.stop_req) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 250000 };
        int sel = lwip_select(fd + 1, &rfds, NULL, NULL, &tv);
        if (sel <= 0) {
            continue;
        }
        struct sockaddr_in6 peer;
        socklen_t plen = sizeof(peer);
        int cfd = lwip_accept(fd, (struct sockaddr *)&peer, &plen);
        if (cfd >= 0) {
            s_ap.connections++;
            AP_LOGI("AirPlay IPv6 RTSP client accepted (#%u)\r\n", (unsigned)s_ap.connections);
            handle_rtsp_client(cfd);
            lwip_close(cfd);
        }
    }

    lwip_close(fd);
    s_ap.listen_fd = -1;

exit_task:
    s_ap.running = false;
    s_ap.bound_port = 0U;
    s_ap.thread = NULL;
    bk_cp_boot_release(&s_ap_claim);
    rtos_delete_thread(NULL);
}

bk_err_t bk_cp_airplay_start(uint16_t port)
{
    if (!bk_cp_boot_claim(&s_ap_claim)) {
        return BK_OK;
    }
    s_ap.stop_req = false;
    uint16_t target_port = (port == 0U) ? BK_CP_AIRPLAY_DEFAULT_PORT : port;
    if (rtos_create_thread(&s_ap.thread, BEKEN_DEFAULT_WORKER_PRIORITY, "cp_airplay",
                           (beken_thread_function_t)airplay_server_task,
                           6144U, (beken_thread_arg_t)(uintptr_t)target_port) != BK_OK) {
        AP_LOGE("Failed to start cp_airplay thread\r\n");
        bk_cp_boot_release(&s_ap_claim);
        return BK_ERR_NO_MEM;
    }
    return BK_OK;
}

void bk_cp_airplay_stop(void)
{
    s_ap.stop_req = true;
    for (int i = 0; i < 20 && s_ap.running; ++i) {
        bk_port_sleep_ms(50U);
    }
}

void bk_cp_airplay_get_status(bk_cp_airplay_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    uint16_t full_port = 0U;
    if (bk_cp_airplay_full_is_running(&full_port)) {
        out->running = true;
        out->bound_port = full_port;
    } else {
        out->running = s_ap.running;
        out->bound_port = s_ap.bound_port;
    }
    out->connections = s_ap.connections;
    out->requests = s_ap.requests;
#if LWIP_IPV6
    if (netif_is_up(&g_cdc_ncm_netif) &&
        ip6_addr_ispreferred(netif_ip6_addr_state(&g_cdc_ncm_netif, 0))) {
        const char *addr = ip6addr_ntoa(netif_ip6_addr(&g_cdc_ncm_netif, 0));
        if (addr != NULL && !(addr[0] == ':' && addr[1] == ':' && addr[2] == '\0')) {
            size_t i = 0U;
            for (; addr[i] != '\0' && i + 1U < sizeof(out->ipv6_addr); ++i) {
                char c = addr[i];
                if (c >= 'A' && c <= 'F') {
                    c = (char)(c - 'A' + 'a');
                }
                out->ipv6_addr[i] = c;
            }
            out->ipv6_addr[i] = '\0';
        }
    }
#endif
}

static sw_i2c_handle_t *s_sw_i2c = NULL;
static bk_port_mutex_t s_tp_lock = NULL;
static bool s_tp_hw_ready = false;
static bool s_tp_absent = false; /* bus scanned, no device — stop hammering */
static uint8_t s_gt911_addr = 0U;
static uint8_t s_tp_int_mode = 1U;    /* GT911 0x804D[1:0]: 0=rise 1=fall 2=low 3=high */
static uint8_t s_tp_refresh_ms = 10U; /* GT911 0x8056[3:0] + 5 ms */

static bool touch_lock_acquire(uint32_t timeout_ms)
{
    if (s_tp_lock == NULL && bk_port_mutex_create(false, &s_tp_lock) != BK_OK) {
        return false;
    }
    return bk_port_mutex_lock(s_tp_lock, timeout_ms) == BK_OK;
}

static void touch_lock_release(void)
{
    if (s_tp_lock != NULL) {
        (void)bk_port_mutex_unlock(s_tp_lock);
    }
}

/* Open-drain helpers: HIGH = release to input+pull-up (slave can ACK). */
static void od_release(gpio_id_t pin)
{
    (void)bk_gpio_enable_input(pin);
    (void)bk_gpio_enable_pull(pin);
    (void)bk_gpio_pull_up(pin);
}

static void od_drive_low(gpio_id_t pin)
{
    (void)bk_gpio_disable_input(pin);
    (void)bk_gpio_enable_output(pin);
    (void)bk_gpio_set_output_low(pin);
}

static void od_delay(void)
{
    volatile uint32_t i;
    for (i = 0; i < 40U; ++i) {
    }
}

static bool od_i2c_write_byte(gpio_id_t scl, gpio_id_t sda, uint8_t data)
{
    for (int bit = 7; bit >= 0; --bit) {
        if ((data >> bit) & 1U) {
            od_release(sda);
        } else {
            od_drive_low(sda);
        }
        od_delay();
        od_release(scl);
        od_delay();
        od_drive_low(scl);
        od_delay();
    }
    /* ACK bit from slave */
    od_release(sda);
    od_delay();
    od_release(scl);
    od_delay();
    bool ack = (bk_gpio_get_input(sda) == 0);
    od_drive_low(scl);
    od_delay();
    return ack;
}

static bool od_i2c_start_addr(gpio_id_t scl, gpio_id_t sda, uint8_t addr7, bool read)
{
    od_release(sda);
    od_release(scl);
    od_delay();
    od_drive_low(sda);
    od_delay();
    od_drive_low(scl);
    od_delay();
    return od_i2c_write_byte(scl, sda, (uint8_t)((addr7 << 1) | (read ? 1U : 0U)));
}

static void od_i2c_stop(gpio_id_t scl, gpio_id_t sda)
{
    od_drive_low(sda);
    od_delay();
    od_release(scl);
    od_delay();
    od_release(sda);
    od_delay();
}

static void touch_gpio_diag(void)
{
    gpio_id_t scl = (gpio_id_t)BOARD_TP_I2C_SCL_GPIO;
    gpio_id_t sda = (gpio_id_t)BOARD_TP_I2C_SDA_GPIO;
    bk_err_t e0 = bk_gpio_enable_output(scl);
    bk_err_t e1 = bk_gpio_enable_output(sda);
    bk_err_t e2 = bk_gpio_enable_input(scl);
    bk_err_t e3 = bk_gpio_enable_input(sda);
    od_drive_low(scl);
    od_drive_low(sda);
    uint8_t lo_scl = (uint8_t)bk_gpio_get_input(scl);
    uint8_t lo_sda = (uint8_t)bk_gpio_get_input(sda);
    od_release(scl);
    od_release(sda);
    rtos_delay_milliseconds(1);
    uint8_t hi_scl = (uint8_t)bk_gpio_get_input(scl);
    uint8_t hi_sda = (uint8_t)bk_gpio_get_input(sda);
    AP_LOGI("TP gpio diag out_en scl/sda=%d/%d in_en=%d/%d "
            "driven_low=%u/%u released=%u/%u (expect low 0/0 high 1/1 if pullups OK)\r\n",
            (int)e0, (int)e1, (int)e2, (int)e3,
            (unsigned)lo_scl, (unsigned)lo_sda,
            (unsigned)hi_scl, (unsigned)hi_sda);
}

/* Pure address ACK scan with open-drain bitbang (independent of sw_i2c). */
static void touch_od_scan_once(void)
{
    gpio_id_t scl = (gpio_id_t)BOARD_TP_I2C_SCL_GPIO;
    gpio_id_t sda = (gpio_id_t)BOARD_TP_I2C_SDA_GPIO;
    uint8_t hits[12];
    size_t nh = 0U;
    for (uint8_t a = 0x08U; a < 0x78U; ++a) {
        if (od_i2c_start_addr(scl, sda, a, false)) {
            if (nh < sizeof(hits)) {
                hits[nh++] = a;
            }
        }
        od_i2c_stop(scl, sda);
    }
    if (nh == 0U) {
        AP_LOGW("od_i2c scan: no ACK on SCL=GPIO_%d SDA=GPIO_%d\r\n",
                BOARD_TP_I2C_SCL_GPIO, BOARD_TP_I2C_SDA_GPIO);
    } else {
        AP_LOGI("od_i2c scan hits=%u:", (unsigned)nh);
        for (size_t i = 0U; i < nh; ++i) {
            BK_LOGI(AP_TAG, " 0x%02x", (unsigned)hits[i]);
        }
        BK_LOGI(AP_TAG, "\r\n");
    }
}

static void touch_gt911_hw_reset(bool int_high_for_addr14)
{
    gpio_id_t rst = (gpio_id_t)BOARD_TP_RST_GPIO;
    gpio_id_t irq = (gpio_id_t)BOARD_TP_INT_GPIO;
    gpio_config_t mode = {0};

    /* Match SDK bk_tp_gpio_init: INT level selects GT911 7-bit addr. */
    mode.io_mode = GPIO_OUTPUT_ENABLE;
    mode.pull_mode = GPIO_PULL_DISABLE;
    bk_err_t ei = bk_gpio_set_config(irq, &mode);
    bk_err_t er = bk_gpio_set_config(rst, &mode);
    if (ei != BK_OK || er != BK_OK) {
        AP_LOGW("TP RST/INT gpio config err int=%d rst=%d\r\n", (int)ei, (int)er);
    }
    /* Disable INT IRQ before toggling INT pin during GT911 address-latch reset. */
    (void)bk_gpio_disable_interrupt(irq);
    if (int_high_for_addr14) {
        (void)bk_gpio_set_output_high(irq);
    } else {
        (void)bk_gpio_set_output_low(irq);
    }

    (void)bk_gpio_set_output_low(rst);
    rtos_delay_milliseconds(20);
    (void)bk_gpio_set_output_high(rst);
}

static bool touch_gt911_read_product_id(uint8_t addr, uint32_t *out_id)
{
    uint8_t idb[4] = {0};
    i2c_mem_param_t mp = {
        .dev_addr = addr,
        .mem_addr = CP_GT911_PRODUCT_ID_REG,
        .mem_addr_size = I2C_MEM_ADDR_SIZE_16BIT,
        .data = idb,
        .data_size = sizeof(idb),
        .timeout_ms = 50U,
    };
    bk_err_t er = (s_sw_i2c == NULL) ? BK_ERR_IO : sw_i2c_memory_read(s_sw_i2c, &mp);
    if (er != BK_OK) {
        return false;
    }
    *out_id = (uint32_t)idb[0] | ((uint32_t)idb[1] << 8) |
              ((uint32_t)idb[2] << 16) | ((uint32_t)idb[3] << 24);
    return true;
}

/* One-shot bus scan to find any ACK (GT911 / FT / CST / unknown). */
static void touch_bus_scan_once(void)
{
    static bool scanned = false;
    if (scanned || s_sw_i2c == NULL) {
        return;
    }
    scanned = true;
    uint8_t hits[8];
    size_t nh = 0U;
    for (uint8_t a = 0x08U; a < 0x78U; ++a) {
        uint8_t b = 0U;
        /* sw_i2c_master_write ignores NACK; use memory_read which returns BK_FAIL. */
        i2c_mem_param_t mp = {
            .dev_addr = a,
            .mem_addr = 0U,
            .mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT,
            .data = &b,
            .data_size = 1U,
            .timeout_ms = 20U,
        };
        if (sw_i2c_memory_read(s_sw_i2c, &mp) == BK_OK) {
            if (nh < sizeof(hits)) {
                hits[nh++] = a;
            }
        }
    }
    if (nh == 0U) {
        AP_LOGW("sw_i2c scan: no ACK on SCL=GPIO_%d SDA=GPIO_%d\r\n",
                BOARD_TP_I2C_SCL_GPIO, BOARD_TP_I2C_SDA_GPIO);
    } else {
        AP_LOGI("sw_i2c scan hits=%u:", (unsigned)nh);
        for (size_t i = 0U; i < nh; ++i) {
            BK_LOGI(AP_TAG, " 0x%02x", (unsigned)hits[i]);
        }
        BK_LOGI(AP_TAG, "\r\n");
    }
}

static bk_err_t touch_bus_ensure(void)
{
    if (s_tp_hw_ready && s_sw_i2c != NULL && s_gt911_addr != 0U) {
        return BK_OK;
    }
    if (s_tp_absent) {
        return BK_ERR_NOT_FOUND;
    }

    if (s_sw_i2c == NULL) {
        sw_i2c_config_t cfg = {
            .sda_pin = (gpio_id_t)BOARD_TP_I2C_SDA_GPIO,
            .scl_pin = (gpio_id_t)BOARD_TP_I2C_SCL_GPIO,
        };
        s_sw_i2c = sw_i2c_init(&cfg);
        if (s_sw_i2c == NULL) {
            AP_LOGW("sw_i2c_init(SCL=GPIO_%d SDA=GPIO_%d) failed\r\n",
                    BOARD_TP_I2C_SCL_GPIO, BOARD_TP_I2C_SDA_GPIO);
            return BK_ERR_IO;
        }
    }

    /* Try INT=high (addr 0x14) then INT=low (addr 0x5D), same as Goodix select. */
    const bool k_int_levels[] = { true, false };
    for (size_t t = 0U; t < 2U; ++t) {
        touch_gt911_hw_reset(k_int_levels[t]);
        rtos_delay_milliseconds(100);
        /* Hand INT back to input after address latch. */
        {
            gpio_config_t mode = {0};
            mode.io_mode = GPIO_INPUT_ENABLE;
            mode.pull_mode = GPIO_PULL_DISABLE;
            (void)bk_gpio_set_config((gpio_id_t)BOARD_TP_INT_GPIO, &mode);
        }
        rtos_delay_milliseconds(10);

        static const uint8_t k_addrs[] = { CP_GT911_ADDR_14, CP_GT911_ADDR_5D };
        for (size_t i = 0U; i < sizeof(k_addrs); ++i) {
            uint32_t pid = 0U;
            if (touch_gt911_read_product_id(k_addrs[i], &pid)) {
                AP_LOGI("GT911 pid@0x%02x=0x%08x int_high=%d\r\n",
                        (unsigned)k_addrs[i], (unsigned)pid, k_int_levels[t] ? 1 : 0);
                if (pid == CP_GT911_PRODUCT_ID_CODE) {
                    s_gt911_addr = k_addrs[i];
                    s_tp_hw_ready = true;
                    /* Inspect factory INT trigger mode (0x804D[1:0]) & refresh period (0x8056[3:0]). */
                    uint8_t mod_sw1 = 0x01U;
                    uint8_t refresh = 0x05U;
                    i2c_mem_param_t cfg_mp = {
                        .dev_addr = s_gt911_addr,
                        .mem_addr = CP_GT911_MODULE_SW1_REG,
                        .mem_addr_size = I2C_MEM_ADDR_SIZE_16BIT,
                        .data = &mod_sw1,
                        .data_size = 1U,
                        .timeout_ms = 20U,
                    };
                    if (sw_i2c_memory_read(s_sw_i2c, &cfg_mp) == BK_OK) {
                        s_tp_int_mode = mod_sw1 & 0x03U;
                    }
                    cfg_mp.mem_addr = CP_GT911_REFRESH_REG;
                    cfg_mp.data = &refresh;
                    if (sw_i2c_memory_read(s_sw_i2c, &cfg_mp) == BK_OK) {
                        s_tp_refresh_ms = (uint8_t)(5U + (refresh & 0x0FU));
                    }
                    AP_LOGI("GT911 ready addr=0x%02x int_mode=%u refresh_ms=%u sw_i2c SCL=GPIO_%d SDA=GPIO_%d\r\n",
                            (unsigned)s_gt911_addr, (unsigned)s_tp_int_mode, (unsigned)s_tp_refresh_ms,
                            BOARD_TP_I2C_SCL_GPIO, BOARD_TP_I2C_SDA_GPIO);
                    return BK_OK;
                }
            }
        }
    }

    touch_gpio_diag();
    touch_od_scan_once();
    touch_bus_scan_once();
    s_tp_absent = true;
    AP_LOGW("GT911 absent on LCD2 TP bus (SCL=GPIO_%d SDA=GPIO_%d RST=GPIO_%d INT=GPIO_%d). "
            "Check flex orientation / TP_VDD / chip model (not GT911?).\r\n",
            BOARD_TP_I2C_SCL_GPIO, BOARD_TP_I2C_SDA_GPIO,
            BOARD_TP_RST_GPIO, BOARD_TP_INT_GPIO);
    return BK_ERR_NOT_FOUND;
}

static bk_err_t touch_probe_internal(const bk_cp_display_cfg_t *disp_cfg,
                                     bk_cp_touch_probe_t *out,
                                     bool force_reprobe,
                                     bool *out_ready)
{
    if (disp_cfg == NULL || out == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (out_ready != NULL) {
        *out_ready = false;
    }

    if (!touch_lock_acquire(500U)) {
        snprintf(out->chip_name, sizeof(out->chip_name), "BUSY");
        return BK_ERR_TIMEOUT;
    }

    if (force_reprobe) {
        /* CLI re-probe: clear sticky absent so a re-seat of the flex can be tested. */
        s_tp_absent = false;
        s_tp_hw_ready = false;
        s_gt911_addr = 0U;
    }

    if (touch_bus_ensure() != BK_OK || s_gt911_addr == 0U) {
        touch_lock_release();
        snprintf(out->chip_name, sizeof(out->chip_name), "NONE");
        return BK_ERR_NOT_FOUND;
    }

    out->detected = true;
    out->i2c_addr = s_gt911_addr;
    snprintf(out->chip_name, sizeof(out->chip_name), "GT911_%02X", (unsigned)s_gt911_addr);

    /* Burst-read STATUS (0x814E) + POINT1 track_id/x/y (0x814F..0x8153) in 1 I2C transaction. */
    uint8_t buf[6] = {0};
    i2c_mem_param_t mp = {
        .dev_addr = s_gt911_addr,
        .mem_addr = CP_GT911_STATUS_REG,
        .mem_addr_size = I2C_MEM_ADDR_SIZE_16BIT,
        .data = buf,
        .data_size = sizeof(buf),
        .timeout_ms = 20U,
    };
    if (s_sw_i2c != NULL &&
        sw_i2c_memory_read(s_sw_i2c, &mp) == BK_OK && (buf[0] & 0x80U) != 0U) {
        if (out_ready != NULL) {
            *out_ready = true;
        }
        uint8_t cnt = buf[0] & 0x0FU;
        if (cnt > 0U) {
            out->touching = true;
            out->raw_x = (uint16_t)(((uint16_t)buf[3] << 8) | buf[2]);
            out->raw_y = (uint16_t)(((uint16_t)buf[5] << 8) | buf[4]);
        }
        uint8_t zero = 0U;
        mp.mem_addr = CP_GT911_STATUS_REG;
        mp.data = &zero;
        mp.data_size = 1U;
        (void)sw_i2c_memory_write(s_sw_i2c, &mp);
    }
    touch_lock_release();

    (void)bk_cp_hid_from_panel_touch(disp_cfg,
                                     out->touching,
                                     out->raw_x,
                                     out->raw_y,
                                     &out->cp_x,
                                     &out->cp_y,
                                     out->hid_report);
    return BK_OK;
}

static struct {
    volatile bool running;
    volatile bool stop_req;
    beken_thread_t thread;
    beken_semaphore_t irq_sem;
    volatile bool irq_sem_ready;
    volatile bool irq_armed;
    bool irq_level_triggered;
    volatile uint32_t irq_cnt;
    uint32_t last_i2c_ms;
    uint32_t last_hid_ms;
    bk_cp_display_cfg_t disp;
    bool dragging;
    uint16_t last_x;
    uint16_t last_y;
    uint16_t last_raw_x;
    uint16_t last_raw_y;
    uint32_t sent;
} s_touch;

static void touch_int_gpio_isr(gpio_id_t gpio_id)
{
    (void)gpio_id;
    s_touch.irq_cnt++;
    if (s_touch.irq_level_triggered) {
        (void)bk_gpio_disable_interrupt((gpio_id_t)BOARD_TP_INT_GPIO);
    }
    if (s_touch.irq_armed && s_touch.irq_sem_ready) {
        (void)rtos_set_semaphore(&s_touch.irq_sem);
    }
}

static void touch_irq_disarm(void)
{
    if (s_touch.irq_armed) {
        s_touch.irq_armed = false;
        (void)bk_gpio_disable_interrupt((gpio_id_t)BOARD_TP_INT_GPIO);
        (void)bk_gpio_register_isr((gpio_id_t)BOARD_TP_INT_GPIO, NULL);
    }
}

static void touch_irq_arm(void)
{
    if (!s_tp_hw_ready) {
        return;
    }
    if (!s_touch.irq_sem_ready) {
        if (rtos_init_semaphore_ex(&s_touch.irq_sem, 1, 0) != BK_OK) {
            AP_LOGW("GT911 IRQ sem init failed; staying on polling\r\n");
            return;
        }
        s_touch.irq_sem_ready = true;
    }
    gpio_int_type_t itype = GPIO_INT_TYPE_FALLING_EDGE;
    bool level = false;
    switch (s_tp_int_mode & 0x03U) {
        case 0U:
            itype = GPIO_INT_TYPE_RISING_EDGE;
            break;
        case 1U:
            itype = GPIO_INT_TYPE_FALLING_EDGE;
            break;
        case 2U:
            itype = GPIO_INT_TYPE_LOW_LEVEL;
            level = true;
            break;
        case 3U:
            itype = GPIO_INT_TYPE_HIGH_LEVEL;
            level = true;
            break;
        default:
            break;
    }
    gpio_id_t pin = (gpio_id_t)BOARD_TP_INT_GPIO;
    s_touch.irq_level_triggered = level;
    (void)bk_gpio_disable_interrupt(pin);
    if (bk_gpio_register_isr(pin, touch_int_gpio_isr) == BK_OK &&
        bk_gpio_set_interrupt_type(pin, itype) == BK_OK &&
        bk_gpio_enable_interrupt(pin) == BK_OK) {
        s_touch.irq_armed = true;
        AP_LOGI("GT911 INT IRQ armed on GPIO_%d (mode=%u level=%d)\r\n",
                BOARD_TP_INT_GPIO, (unsigned)s_tp_int_mode, level ? 1 : 0);
    } else {
        AP_LOGW("GT911 INT IRQ arm failed on GPIO_%d; falling back to polling\r\n",
                BOARD_TP_INT_GPIO);
        s_touch.irq_armed = false;
    }
}

static bool touch_read_raw(uint16_t *x, uint16_t *y, bool *touching, bool *ready)
{
    bk_cp_touch_probe_t tp;
    uint32_t t0 = rtos_get_time();
    bk_err_t err = touch_probe_internal(&s_touch.disp, &tp, false, ready);
    s_touch.last_i2c_ms = rtos_get_time() - t0;
    if (err != BK_OK || !tp.detected) {
        return false;
    }
    *touching = tp.touching;
    *x = tp.raw_x;
    *y = tp.raw_y;
    return true;
}

bk_err_t bk_cp_touch_probe_i2c(const bk_cp_display_cfg_t *disp_cfg, bk_cp_touch_probe_t *out)
{
    bool was_armed = s_touch.irq_armed;
    if (was_armed) {
        touch_irq_disarm();
    }
    bk_err_t err = touch_probe_internal(disp_cfg, out, true, NULL);
    if (err == BK_OK && was_armed) {
        touch_irq_arm();
    }
    return err;
}

static bool touch_send_hid(bool active, uint16_t panel_x, uint16_t panel_y)
{
    uint32_t epoch = airplay_control_port_hid_epoch();
    if (epoch == 0U) {
        return false;
    }
    uint8_t report[BK_CP_HID_TOUCH_REPORT_BYTES];
    if (!active) {
        if (!s_touch.dragging) {
            return false;
        }
        bk_cp_hid_build_touch_report(false, s_touch.last_x, s_touch.last_y, report);
    } else {
        uint16_t cx = 0U;
        uint16_t cy = 0U;
        if (!bk_cp_hid_from_panel_touch(&s_touch.disp, true, panel_x, panel_y, &cx, &cy, report)) {
            return false;
        }
        s_touch.last_x = cx;
        s_touch.last_y = cy;
    }
    uint32_t t0 = rtos_get_time();
    if (!airplay_control_port_send_hid_for_epoch(epoch, CP_TOUCH_HID_UID, report,
                                                 BK_CP_HID_TOUCH_REPORT_BYTES)) {
        return false;
    }
    s_touch.last_hid_ms = rtos_get_time() - t0;
    s_touch.sent++;
    if ((s_touch.sent <= 3U) || ((s_touch.sent % 50U) == 0U)) {
        AP_LOGI("HID touch active=%d panel=(%u,%u) cp=(%u,%u) sent=%u irq=%u i2c_ms=%u hid_ms=%u\r\n",
                active ? 1 : 0, (unsigned)panel_x, (unsigned)panel_y,
                (unsigned)s_touch.last_x, (unsigned)s_touch.last_y,
                (unsigned)s_touch.sent, (unsigned)s_touch.irq_cnt,
                (unsigned)s_touch.last_i2c_ms, (unsigned)s_touch.last_hid_ms);
    }
    return true;
}

static void touch_service_task(void *arg)
{
    (void)arg;
    uint32_t miss = 0U;
    AP_LOGI("touch service started (sw_i2c GT911 prio=%u RST=GPIO_%d INT=GPIO_%d -> AirPlay HID)\r\n",
            (unsigned)CP_TOUCH_THREAD_PRIO, BOARD_TP_RST_GPIO, BOARD_TP_INT_GPIO);
    /* One-time bus bring-up with HW reset before arming INT IRQ. */
    if (touch_lock_acquire(500U)) {
        if (touch_bus_ensure() == BK_OK) {
            touch_irq_arm();
        }
        touch_lock_release();
    }
    uint32_t last_ready_ms = rtos_get_time();
    while (!s_touch.stop_req) {
        uint16_t rx = 0U;
        uint16_t ry = 0U;
        bool touching = false;
        bool ready = false;
        if (touch_read_raw(&rx, &ry, &touching, &ready)) {
            if (s_touch.irq_armed && s_touch.irq_level_triggered) {
                (void)bk_gpio_enable_interrupt((gpio_id_t)BOARD_TP_INT_GPIO);
            }
            miss = 0U;
            uint32_t now_ms = rtos_get_time();
            if (ready) {
                last_ready_ms = now_ms;
                if (touching) {
                    if (!s_touch.dragging || rx != s_touch.last_raw_x || ry != s_touch.last_raw_y) {
                        if (touch_send_hid(true, rx, ry)) {
                            s_touch.dragging = true;
                            s_touch.last_raw_x = rx;
                            s_touch.last_raw_y = ry;
                        }
                    }
                } else if (s_touch.dragging) {
                    (void)touch_send_hid(false, 0U, 0U);
                    s_touch.dragging = false;
                }
            } else if (s_touch.dragging && ((now_ms - last_ready_ms) >= CP_TOUCH_IDLE_RELEASE_MS)) {
                (void)touch_send_hid(false, 0U, 0U);
                s_touch.dragging = false;
                last_ready_ms = now_ms;
            }
            if (s_touch.irq_armed && s_touch.irq_sem_ready) {
                uint32_t wait_ms = s_touch.dragging ? CP_TOUCH_ACTIVE_POLL_MS : CP_TOUCH_IDLE_POLL_MS;
                (void)rtos_get_semaphore(&s_touch.irq_sem, wait_ms);
            } else {
                rtos_delay_milliseconds(CP_TOUCH_ACTIVE_POLL_MS);
            }
        } else {
            if (s_touch.dragging) {
                (void)touch_send_hid(false, 0U, 0U);
                s_touch.dragging = false;
            }
            /* Only retry bring-up if we previously had a chip (drop-off). */
            if (!s_tp_absent && (++miss % 250U) == 0U) {
                if (touch_lock_acquire(500U)) {
                    touch_irq_disarm();
                    s_tp_hw_ready = false;
                    s_gt911_addr = 0U;
                    if (touch_bus_ensure() == BK_OK) {
                        touch_irq_arm();
                    }
                    touch_lock_release();
                }
            }
            rtos_delay_milliseconds(s_tp_absent ? 200U : CP_TOUCH_ACTIVE_POLL_MS);
            /* Re-enable level IRQ only after backoff delay to avoid IRQ spin if I2C clear failed. */
            if (s_touch.irq_armed && s_touch.irq_level_triggered) {
                (void)bk_gpio_enable_interrupt((gpio_id_t)BOARD_TP_INT_GPIO);
            }
        }
    }
    touch_irq_disarm();
    s_touch.running = false;
    s_touch.thread = NULL;
    rtos_delete_thread(NULL);
}

bk_err_t bk_cp_touch_service_start(const bk_cp_display_cfg_t *disp_cfg)
{
    if (disp_cfg == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (s_touch.running) {
        s_touch.disp = *disp_cfg;
        return BK_OK;
    }
    s_touch.disp = *disp_cfg;
    s_touch.stop_req = false;
    s_touch.dragging = false;
    s_touch.sent = 0U;
    s_touch.irq_cnt = 0U;
    s_touch.last_i2c_ms = 0U;
    s_touch.last_hid_ms = 0U;
    if (rtos_create_thread(&s_touch.thread, CP_TOUCH_THREAD_PRIO, "cp_touch",
                           (beken_thread_function_t)touch_service_task,
                           CP_TOUCH_STACK_BYTES, NULL) != BK_OK) {
        AP_LOGE("create cp_touch task failed\r\n");
        return BK_ERR_NO_MEM;
    }
    s_touch.running = true;
    return BK_OK;
}

void bk_cp_touch_service_stop(void)
{
    if (!s_touch.running) {
        return;
    }
    s_touch.stop_req = true;
    touch_irq_disarm();
    if (s_touch.irq_sem_ready) {
        (void)rtos_set_semaphore(&s_touch.irq_sem);
    }
    for (uint32_t i = 0U; i < 50U && s_touch.running; ++i) {
        rtos_delay_milliseconds(20);
    }
    /* Keep irq_sem allocated across stop/start to avoid SMP deinit races with an
     * in-flight GPIO ISR on the peer core. */
}

bk_err_t bk_cp_touch_inject(const bk_cp_display_cfg_t *disp_cfg,
                            bool active,
                            uint16_t panel_x,
                            uint16_t panel_y,
                            uint16_t *out_cp_x,
                            uint16_t *out_cp_y)
{
    if (disp_cfg == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    uint32_t epoch = airplay_control_port_hid_epoch();
    if (epoch == 0U) {
        return BK_ERR_INVALID_STATE;
    }
    bool dragging = true;
    bk_cp_touch_point_t pt;
    memset(&pt, 0, sizeof(pt));
    if (!bk_cp_display_map_touch(disp_cfg, panel_x, panel_y, active, &dragging, &pt)) {
        return BK_ERR_INVALID_ARG;
    }
    uint8_t report[BK_CP_HID_TOUCH_REPORT_BYTES];
    bk_cp_hid_build_touch_report(active, pt.x, pt.y, report);
    if (out_cp_x != NULL) {
        *out_cp_x = pt.x;
    }
    if (out_cp_y != NULL) {
        *out_cp_y = pt.y;
    }
    if (!airplay_control_port_send_hid_for_epoch(epoch, CP_TOUCH_HID_UID, report,
                                                 BK_CP_HID_TOUCH_REPORT_BYTES)) {
        return BK_ERR_IO;
    }
    return BK_OK;
}

#else

bk_err_t bk_cp_airplay_start(uint16_t port)
{
    (void)port;
    return BK_ERR_NOT_SUPPORTED;
}

void bk_cp_airplay_stop(void)
{
}

void bk_cp_airplay_get_status(bk_cp_airplay_status_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}

bk_err_t bk_cp_touch_probe_i2c(const bk_cp_display_cfg_t *disp_cfg, bk_cp_touch_probe_t *out)
{
    (void)disp_cfg;
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_touch_service_start(const bk_cp_display_cfg_t *disp_cfg)
{
    (void)disp_cfg;
    return BK_ERR_NOT_SUPPORTED;
}

void bk_cp_touch_service_stop(void)
{
}

bk_err_t bk_cp_touch_inject(const bk_cp_display_cfg_t *disp_cfg,
                            bool active,
                            uint16_t panel_x,
                            uint16_t panel_y,
                            uint16_t *out_cp_x,
                            uint16_t *out_cp_y)
{
    (void)disp_cfg; (void)active; (void)panel_x; (void)panel_y;
    (void)out_cp_x; (void)out_cp_y;
    return BK_ERR_NOT_SUPPORTED;
}

void bk_cp_airplay_set_display(void *dpu_handle, uint16_t panel_w, uint16_t panel_h)
{
    (void)dpu_handle; (void)panel_w; (void)panel_h;
}

void bk_cp_airplay_set_auth_provider(const void *auth_provider)
{
    (void)auth_provider;
}

bool bk_cp_airplay_full_is_running(uint16_t *out_port)
{
    if (out_port != NULL) {
        *out_port = 0U;
    }
    return false;
}

bk_err_t bk_cp_airplay_full_prebind(void)
{
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_airplay_full_prebind_ncm(void)
{
    return BK_ERR_NOT_SUPPORTED;
}

void bk_cp_airplay_set_first_frame_cb(bk_cp_airplay_boot_ready_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
}

void bk_cp_airplay_full_request_start(void)
{
}

bk_err_t bk_cp_airplay_full_start_accept(void)
{
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_airplay_full_start(char *out_dev_id, size_t dev_cap,
                                  char *out_pubkey, size_t pk_cap,
                                  char *out_srcver, size_t sv_cap,
                                  uint16_t *out_port)
{
    (void)out_dev_id; (void)dev_cap; (void)out_pubkey; (void)pk_cap;
    (void)out_srcver; (void)sv_cap; (void)out_port;
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_airplay_full_stop(void)
{
    return BK_OK;
}

#endif
