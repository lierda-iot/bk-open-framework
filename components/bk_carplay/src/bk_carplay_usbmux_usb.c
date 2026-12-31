/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * CherryUSB Host Class Driver for Apple USBMUX (Class 0xFF, SubClass 0xFE, Protocol 0x02).
 * Binds Bulk IN/OUT endpoints on iPhone CarPlay config, runs USBMUX v2 + Lockdown probe,
 * and exposes thread-safe blocking multi-channel TCP streams (bk_cp_mux_stream_*).
 */
#include "bk_carplay.h"
#include "bk_carplay_usbmux.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY

#include <string.h>
#include <os/os.h>
#include "usbh_core.h"

#define USBMUX_DEV_FORMAT      "/dev/usbmux"
#define USBMUX_RX_BUF_SIZE     2048U
#define USBMUX_TX_BUF_SIZE     1024U
#define USBMUX_REASM_SIZE      4096U
#define USBMUX_STREAM_RING_CAP 16384U
#define USBMUX_ETIMEDOUT       110

typedef struct {
    volatile uint32_t token;
    uint16_t local_port;
    volatile bool established;
    volatile bool closed;
    beken_semaphore_t evt_sem;
    bool evt_sem_ready;
    uint8_t *ring;
    size_t head;
    size_t tail;
    size_t count;
} usbmux_stream_slot_t;

struct usbh_apple_usbmux {
    struct usbh_hubport *hport;
    struct usb_endpoint_descriptor *bulkin;
    struct usb_endpoint_descriptor *bulkout;
    struct usbh_urb bulkin_urb;
    struct usbh_urb bulkout_urb;
    uint8_t intf;
    volatile bool active;
    volatile bool thread_running;
    volatile bool lockdown_ok;
    volatile uint32_t generation;
    bk_cp_usbmux_t proto;
};

static struct usbh_apple_usbmux g_usbmux_cls;
static uint32_t s_worker_live_gen;
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_usbmux_rx_pkt[USBMUX_RX_BUF_SIZE];
static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t g_usbmux_tx_pkt[USBMUX_TX_BUF_SIZE];
static __attribute__((section(".psram.bss"))) uint8_t g_usbmux_reasm[USBMUX_REASM_SIZE];

static bk_port_mutex_t s_mux_lock = NULL;
static usbmux_stream_slot_t s_streams[BK_CP_USBMUX_MAX_CHANNELS];

static bk_cp_usbmux_event_cb_t s_evt_cb = NULL;
static void *s_evt_ctx = NULL;

static void ensure_mux_lock(void)
{
    if (s_mux_lock == NULL) {
        /* Non-recursive so the timed lock calls below can fail on BK7259.
         * A recursive mutex on that port ignores timeout_ms. */
        (void)bk_port_mutex_create(false, &s_mux_lock);
    }
}

static usbmux_stream_slot_t *find_stream_by_port(uint16_t local_port)
{
    for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
        if (s_streams[i].token != 0U && s_streams[i].local_port == local_port) {
            return &s_streams[i];
        }
    }
    return NULL;
}

static usbmux_stream_slot_t *find_stream_by_token(uint32_t token)
{
    if (token == 0U) {
        return NULL;
    }
    for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
        if (s_streams[i].token == token) {
            return &s_streams[i];
        }
    }
    return NULL;
}

static void stream_signal(usbmux_stream_slot_t *st)
{
    if (st != NULL && st->evt_sem_ready) {
        (void)rtos_set_semaphore(&st->evt_sem);
    }
}

static void on_tcp_event(uint16_t local_port,
                         bk_cp_usbmux_tcp_evt_t evt,
                         const uint8_t *data,
                         size_t len,
                         void *ctx)
{
    (void)ctx;
    usbmux_stream_slot_t *st = find_stream_by_port(local_port);
    if (st == NULL) {
        return;
    }
    if (evt == BK_CP_USBMUX_TCP_CONNECTED) {
        st->established = true;
        stream_signal(st);
    } else if (evt == BK_CP_USBMUX_TCP_CLOSED) {
        st->closed = true;
        stream_signal(st);
    } else if (evt == BK_CP_USBMUX_TCP_DATA && data != NULL && len > 0U) {
        if (st->ring == NULL || USBMUX_STREAM_RING_CAP - st->count < len) {
            USB_LOG_ERR("USBMUX: stream ring overflow port=%u\r\n", (unsigned)local_port);
            st->closed = true;
            stream_signal(st);
            return;
        }
        size_t first = USBMUX_STREAM_RING_CAP - st->tail;
        if (first > len) {
            first = len;
        }
        memcpy(st->ring + st->tail, data, first);
        if (len > first) {
            memcpy(st->ring, data + first, len - first);
        }
        st->tail = (st->tail + len) % USBMUX_STREAM_RING_CAP;
        st->count += len;
        stream_signal(st);
    }
}

void bk_carplay_usbmux_set_event_cb(bk_cp_usbmux_event_cb_t cb, void *ctx)
{
    s_evt_cb = cb;
    s_evt_ctx = ctx;
}

bool bk_carplay_usbmux_is_connected(void)
{
    return g_usbmux_cls.active;
}

bool bk_carplay_usbmux_is_lockdown_ok(void)
{
    return g_usbmux_cls.lockdown_ok;
}

uint32_t bk_cp_mux_generation(void)
{
    return g_usbmux_cls.generation;
}

bool bk_cp_mux_alive(uint32_t gen)
{
    return g_usbmux_cls.active && g_usbmux_cls.lockdown_ok && g_usbmux_cls.generation == gen;
}

uint32_t bk_cp_mux_stream_open(uint16_t remote_port, uint32_t gen, uint32_t timeout_ms)
{
    if (!bk_cp_mux_alive(gen) || remote_port == 0U || s_mux_lock == NULL) {
        return 0U;
    }
    if (bk_port_mutex_lock(s_mux_lock, 1000U) != BK_OK) {
        return 0U;
    }
    usbmux_stream_slot_t *slot = NULL;
    for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
        if (s_streams[i].token == 0U) {
            slot = &s_streams[i];
            break;
        }
    }
    if (slot == NULL) {
        bk_port_mutex_unlock(s_mux_lock);
        return 0U;
    }
    if (slot->ring == NULL) {
        slot->ring = (uint8_t *)bk_port_malloc(USBMUX_STREAM_RING_CAP, BK_MEM_CAP_PSRAM, "cp_mux_rx");
        if (slot->ring == NULL) {
            bk_port_mutex_unlock(s_mux_lock);
            return 0U;
        }
    }
    if (!slot->evt_sem_ready && rtos_init_semaphore(&slot->evt_sem, 1) == BK_OK) {
        slot->evt_sem_ready = true;
    }
    uint16_t local_port = 0U;
    if (!bk_cp_usbmux_tcp_open(&g_usbmux_cls.proto, remote_port, &local_port)) {
        bk_port_mutex_unlock(s_mux_lock);
        return 0U;
    }
    uint32_t token = ((gen & 0xFFFFU) << 16) | (uint32_t)local_port;
    slot->local_port = local_port;
    slot->established = false;
    slot->closed = false;
    slot->head = 0U;
    slot->tail = 0U;
    slot->count = 0U;
    slot->token = token;
    bk_port_mutex_unlock(s_mux_lock);

    uint64_t deadline = bk_port_get_time_ms() + (timeout_ms ? timeout_ms : 5000U);
    while (bk_cp_mux_alive(gen) && !slot->established && !slot->closed) {
        uint64_t now = bk_port_get_time_ms();
        if (now >= deadline) {
            break;
        }
        uint32_t rem = (uint32_t)(deadline - now);
        if (slot->evt_sem_ready) {
            (void)rtos_get_semaphore(&slot->evt_sem, rem < 50U ? rem : 50U);
        } else {
            bk_port_sleep_ms(rem < 10U ? rem : 10U);
        }
    }
    if (!slot->established || slot->closed || !bk_cp_mux_alive(gen)) {
        bk_cp_mux_stream_close(token);
        return 0U;
    }
    return token;
}

int bk_cp_mux_stream_read(uint32_t token, uint8_t *out, size_t len, uint32_t timeout_ms)
{
    if (token == 0U || out == NULL || len == 0U || s_mux_lock == NULL) {
        return -1;
    }
    uint64_t deadline = bk_port_get_time_ms() + timeout_ms;
    for (;;) {
        if (bk_port_mutex_lock(s_mux_lock, 500U) != BK_OK) {
            return -1;
        }
        usbmux_stream_slot_t *st = find_stream_by_token(token);
        if (st == NULL || !g_usbmux_cls.active || (uint16_t)(token >> 16) != (uint16_t)g_usbmux_cls.generation) {
            bk_port_mutex_unlock(s_mux_lock);
            return -1;
        }
        if (st->count > 0U) {
            size_t take = (len < st->count) ? len : st->count;
            size_t first = USBMUX_STREAM_RING_CAP - st->head;
            if (first > take) {
                first = take;
            }
            memcpy(out, st->ring + st->head, first);
            if (take > first) {
                memcpy(out + first, st->ring, take - first);
            }
            st->head = (st->head + take) % USBMUX_STREAM_RING_CAP;
            st->count -= take;
            bk_port_mutex_unlock(s_mux_lock);
            return (int)take;
        }
        bool closed = st->closed;
        bool has_sem = st->evt_sem_ready;
        beken_semaphore_t *sem_ptr = &st->evt_sem;
        bk_port_mutex_unlock(s_mux_lock);
        if (closed) {
            return -1;
        }
        uint64_t now = bk_port_get_time_ms();
        if (now >= deadline) {
            return 0;
        }
        uint32_t rem = (uint32_t)(deadline - now);
        if (has_sem) {
            (void)rtos_get_semaphore(sem_ptr, rem < 50U ? rem : 50U);
        } else {
            bk_port_sleep_ms(rem < 5U ? rem : 5U);
        }
    }
}

bool bk_cp_mux_stream_write(uint32_t token, const uint8_t *data, size_t len)
{
    if (token == 0U || (data == NULL && len > 0U) || s_mux_lock == NULL) {
        return false;
    }
    if (bk_port_mutex_lock(s_mux_lock, 2000U) != BK_OK) {
        return false;
    }
    usbmux_stream_slot_t *st = find_stream_by_token(token);
    bool ok = false;
    if (st != NULL && g_usbmux_cls.active && !st->closed &&
        (uint16_t)(token >> 16) == (uint16_t)g_usbmux_cls.generation) {
        ok = bk_cp_usbmux_tcp_send(&g_usbmux_cls.proto, st->local_port, data, len);
    }
    bk_port_mutex_unlock(s_mux_lock);
    return ok;
}

void bk_cp_mux_stream_close(uint32_t token)
{
    if (token == 0U || s_mux_lock == NULL) {
        return;
    }
    if (bk_port_mutex_lock(s_mux_lock, 1000U) != BK_OK) {
        return;
    }
    usbmux_stream_slot_t *st = find_stream_by_token(token);
    if (st != NULL) {
        if (g_usbmux_cls.active && (uint16_t)(token >> 16) == (uint16_t)g_usbmux_cls.generation) {
            bk_cp_usbmux_tcp_close(&g_usbmux_cls.proto, st->local_port);
        }
        st->closed = true;
        st->established = false;
        st->token = 0U;
        st->head = 0U;
        st->tail = 0U;
        st->count = 0U;
    }
    bk_port_mutex_unlock(s_mux_lock);
}

static bool usbmux_usb_tx(const uint8_t *data, size_t len, void *ctx)
{
    struct usbh_apple_usbmux *cls = (struct usbh_apple_usbmux *)ctx;
    if (cls == NULL || !cls->active || cls->hport == NULL || cls->bulkout == NULL) {
        return false;
    }
    if (len == 0U || len > sizeof(g_usbmux_tx_pkt)) {
        return false;
    }
    memcpy(g_usbmux_tx_pkt, data, len);
    usbh_bulk_urb_fill(&cls->bulkout_urb,
                       cls->hport,
                       cls->bulkout,
                       g_usbmux_tx_pkt,
                       (uint32_t)len,
                       2000U,
                       NULL,
                       NULL);
    int ret = usbh_submit_urb(&cls->bulkout_urb);
    if (ret < 0) {
        USB_LOG_ERR("USBMUX TX failed len=%u ret=%d\r\n", (unsigned)len, ret);
        return false;
    }
    return true;
}

static void usbmux_on_ready(bool lockdown_ok, void *ctx)
{
    struct usbh_apple_usbmux *cls = (struct usbh_apple_usbmux *)ctx;
    cls->lockdown_ok = lockdown_ok;
    USB_LOG_INFO("USBMUX: LOCKDOWN QueryType %s (body=%u bytes)\r\n",
                 lockdown_ok ? "VERIFIED" : "MISMATCH",
                 (unsigned)cls->proto.reply_body_used);
    if (s_evt_cb != NULL) {
        s_evt_cb(true, lockdown_ok, s_evt_ctx);
    }
}

static void usbmux_rx_thread(CONFIG_USB_OSAL_THREAD_SET_ARGV)
{
    (void)CONFIG_USB_OSAL_THREAD_GET_ARGV;
    struct usbh_apple_usbmux *cls = &g_usbmux_cls;
    uint32_t my_gen = cls->generation;
    cls->thread_running = true;

    USB_LOG_INFO("USBMUX: worker started (in=0x%02x out=0x%02x gen=%u)\r\n",
                 cls->bulkin ? cls->bulkin->bEndpointAddress : 0,
                 cls->bulkout ? cls->bulkout->bEndpointAddress : 0,
                 (unsigned)cls->generation);

    if (bk_port_mutex_lock(s_mux_lock, 1000U) == BK_OK) {
        bk_cp_usbmux_init(&cls->proto,
                          g_usbmux_reasm,
                          sizeof(g_usbmux_reasm),
                          usbmux_usb_tx,
                          usbmux_on_ready,
                          cls);
        bk_cp_usbmux_set_tcp_cb(&cls->proto, on_tcp_event, cls);
        bk_port_mutex_unlock(s_mux_lock);
    }

    /* Brief settle delay for iPhone usbmuxd after SET_CONFIGURATION */
    usb_osal_msleep(150);

    bool started = false;
    if (cls->active && bk_port_mutex_lock(s_mux_lock, 1000U) == BK_OK) {
        started = bk_cp_usbmux_start(&cls->proto);
        bk_port_mutex_unlock(s_mux_lock);
    }
    if (started) {
        USB_LOG_INFO("USBMUX: Version 2 handshake sent\r\n");
    } else {
        USB_LOG_ERR("USBMUX: Version 2 send failed\r\n");
    }

    while (cls->active) {
        usbh_bulk_urb_fill(&cls->bulkin_urb,
                           cls->hport,
                           cls->bulkin,
                           g_usbmux_rx_pkt,
                           sizeof(g_usbmux_rx_pkt),
                           2000U,
                           NULL,
                           NULL);
        int ret = usbh_submit_urb(&cls->bulkin_urb);
        if (ret == -USB_ERR_TIMEOUT || ret == -USBMUX_ETIMEDOUT) {
            if (cls->active && !cls->lockdown_ok &&
                bk_port_mutex_lock(s_mux_lock, 1000U) == BK_OK) {
                if (!cls->proto.version_ok) {
                    bool resent = bk_cp_usbmux_start(&cls->proto);
                    if (resent) {
                        USB_LOG_INFO("USBMUX: Version 2 handshake resent\r\n");
                    }
                } else {
                    /* Version 2 succeeded but Lockdown QueryType got no reply (e.g. rapid replug):
                     * reset protocol state and restart V2 -> TCP 62078 -> QueryType. */
                    bk_cp_usbmux_init(&cls->proto,
                                      g_usbmux_reasm,
                                      sizeof(g_usbmux_reasm),
                                      usbmux_usb_tx,
                                      usbmux_on_ready,
                                      cls);
                    bk_cp_usbmux_set_tcp_cb(&cls->proto, on_tcp_event, cls);
                    bool resent = bk_cp_usbmux_start(&cls->proto);
                    if (resent) {
                        USB_LOG_INFO("USBMUX: Lockdown QueryType timeout; restarted V2 handshake\r\n");
                    }
                }
                bk_port_mutex_unlock(s_mux_lock);
            }
            continue;
        }
        if (ret < 0) {
            if (cls->active) {
                USB_LOG_WRN("USBMUX: RX urb stopped ret=%d\r\n", ret);
            }
            break;
        }
        uint32_t got = cls->bulkin_urb.actual_length;
        if (got > 0U) {
            bool fed = false;
            if (bk_port_mutex_lock(s_mux_lock, 2000U) == BK_OK) {
                fed = bk_cp_usbmux_feed(&cls->proto, g_usbmux_rx_pkt, got);
                bk_port_mutex_unlock(s_mux_lock);
            }
            if (!fed) {
                USB_LOG_ERR("USBMUX: protocol parse failed after %uB\r\n", (unsigned)got);
                break;
            }
        }
    }

    USB_LOG_INFO("USBMUX: worker exiting\r\n");
    if (bk_cp_usbmux_worker_release(&s_worker_live_gen, my_gen)) {
        cls->thread_running = false;
    }
    usb_osal_thread_delete(NULL);
}

static int usbh_apple_usbmux_connect(struct usbh_hubport *hport, uint8_t intf)
{
    if (hport == NULL || hport->device_desc.idVendor != BK_CARPLAY_APPLE_VID) {
        return -USB_ERR_NODEV;
    }

    ensure_mux_lock();
    struct usbh_apple_usbmux *cls = &g_usbmux_cls;
    if (cls->thread_running) {
        cls->active = false;
        if (cls->bulkin != NULL) {
            usbh_kill_urb(&cls->bulkin_urb);
        }
        if (cls->bulkout != NULL) {
            usbh_kill_urb(&cls->bulkout_urb);
        }
        for (int i = 0; i < 50 && cls->thread_running; ++i) {
            usb_osal_msleep(10);
        }
    }

    uint32_t slot_gen = cls->generation;
    if (!bk_cp_usbmux_worker_claim(&slot_gen, &s_worker_live_gen, cls->thread_running)) {
        USB_LOG_ERR("USBMUX: previous worker still running; not reusing the slot\r\n");
        return -USB_ERR_BUSY;
    }
    uint32_t next_gen = slot_gen;
    cls->generation = next_gen;

    if (s_mux_lock != NULL && bk_port_mutex_lock(s_mux_lock, 1000U) == BK_OK) {
        for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
            s_streams[i].token = 0U;
            s_streams[i].closed = true;
            s_streams[i].established = false;
            s_streams[i].head = 0U;
            s_streams[i].tail = 0U;
            s_streams[i].count = 0U;
        }
        bk_port_mutex_unlock(s_mux_lock);
    }

    memset(cls, 0, sizeof(*cls));
    cls->hport = hport;
    cls->intf = intf;
    cls->generation = next_gen;

    struct usb_interface_descriptor *idesc = &hport->config.intf[intf].altsetting[0].intf_desc;
    for (uint8_t i = 0; i < idesc->bNumEndpoints; ++i) {
        struct usb_endpoint_descriptor *ep = &hport->config.intf[intf].altsetting[0].ep[i].ep_desc;
        if ((ep->bmAttributes & USB_ENDPOINT_TYPE_MASK) != USB_ENDPOINT_TYPE_BULK) {
            continue;
        }
        if (ep->bEndpointAddress & 0x80U) {
            USBH_EP_INIT(cls->bulkin, ep);
        } else {
            USBH_EP_INIT(cls->bulkout, ep);
        }
    }

    if (cls->bulkin == NULL || cls->bulkout == NULL) {
        USB_LOG_ERR("USBMUX: missing bulk endpoints on IF %u\r\n", (unsigned)intf);
        (void)bk_cp_usbmux_worker_release(&s_worker_live_gen, next_gen);
        return -USB_ERR_INVAL;
    }

    hport->config.intf[intf].priv = cls;
    strncpy(hport->config.intf[intf].devname, USBMUX_DEV_FORMAT, CONFIG_USBHOST_DEV_NAMELEN);
    cls->active = true;
    cls->thread_running = true;

    USB_LOG_INFO("Register Apple USBMUX Class:%s (if=%u in=0x%02x out=0x%02x)\r\n",
                 hport->config.intf[intf].devname,
                 (unsigned)intf,
                 (unsigned)cls->bulkin->bEndpointAddress,
                 (unsigned)cls->bulkout->bEndpointAddress);

    if (s_evt_cb != NULL) {
        s_evt_cb(true, false, s_evt_ctx);
    }

    if (usb_osal_thread_create("usbh_usbmux", 4096, CONFIG_USBHOST_PSC_PRIO + 1, usbmux_rx_thread, NULL) == NULL) {
        USB_LOG_ERR("USBMUX: failed to create worker thread\r\n");
        cls->active = false;
        if (bk_cp_usbmux_worker_release(&s_worker_live_gen, next_gen)) {
            cls->thread_running = false;
        }
        hport->config.intf[intf].priv = NULL;
        return -USB_ERR_NOMEM;
    }
    return 0;
}

static int usbh_apple_usbmux_disconnect(struct usbh_hubport *hport, uint8_t intf)
{
    struct usbh_apple_usbmux *cls = (struct usbh_apple_usbmux *)hport->config.intf[intf].priv;
    if (cls != NULL) {
        cls->active = false;
        cls->lockdown_ok = false;
        cls->generation++;
        if (s_mux_lock != NULL && bk_port_mutex_lock(s_mux_lock, 1000U) == BK_OK) {
            for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
                s_streams[i].closed = true;
                stream_signal(&s_streams[i]);
            }
            bk_port_mutex_unlock(s_mux_lock);
        }
        if (cls->bulkin != NULL) {
            usbh_kill_urb(&cls->bulkin_urb);
        }
        if (cls->bulkout != NULL) {
            usbh_kill_urb(&cls->bulkout_urb);
        }
        for (int i = 0; i < 30 && cls->thread_running; ++i) {
            usb_osal_msleep(10);
        }
        hport->config.intf[intf].priv = NULL;
        if (s_evt_cb != NULL) {
            s_evt_cb(false, false, s_evt_ctx);
        }
        USB_LOG_INFO("Apple USBMUX disconnected\r\n");
    }
    return 0;
}

static const struct usbh_class_driver s_apple_usbmux_driver = {
    .driver_name = "apple_usbmux",
    .connect = usbh_apple_usbmux_connect,
    .disconnect = usbh_apple_usbmux_disconnect,
};

CLASS_INFO_DEFINE const struct usbh_class_info apple_usbmux_class_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .bInterfaceClass = 0xFFU,
    .bInterfaceSubClass = 0xFEU,
    .bInterfaceProtocol = 0x02U,
    .id_table = NULL,
    .class_driver = &s_apple_usbmux_driver,
};

#endif /* CONFIG_USBH_APPLE_CARPLAY */
