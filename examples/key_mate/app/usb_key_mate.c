/* SPDX-License-Identifier: Apache-2.0 */
#include "usb_key_mate.h"

#include <string.h>
#include <soc/soc.h>
#include <os/os.h>

#include "usbd_core.h"
#include "usbd_audio.h"
#include "usbd_hid.h"

extern void usbd_soft_connect(uint8_t busid, uint8_t connect);

#define KM_BUS_ID               0U
#define KM_USBD_MAX_POWER_MA    100U

/* Distinct endpoint indices so TX/RX never share an MUSB index. */
#define KM_AUDIO_IN_EP          0x81U
#define KM_HID_IN_EP            0x82U
#define KM_HID_CONS_IN_EP       0x83U

#define KM_AUDIO_IN_FU_ID       0x02U
#define KM_AUDIO_IN_CH_NUM      1U
#define KM_AUDIO_FRAME_BYTES    2U
#define KM_AUDIO_RES_BITS       16U

/* Feature Unit controls: Master + Ch1 both expose Mute (bit0) + Volume (bit1). */
#define KM_AUDIO_INPUT_CTRL     0x03, 0x03
#define KM_AUDIO_INPUT_CH_MAP   0x0001U

/* Interface numbers: 0=AC, 1=AS(Mic), 2=HID(Boot Keyboard), 3=HID(Consumer Control). */
#define KM_INTF_AUDIO_CTRL      0x00U
#define KM_INTF_AUDIO_STREAM    0x01U
#define KM_INTF_HID_KBD         0x02U
#define KM_INTF_HID_CONS        0x03U
#define KM_INTF_COUNT           4U

#define KM_HID_EP_MPS           8U
#define KM_HID_REPORT_DESC_LEN  63U
#define KM_HID_CONS_EP_MPS      4U
#define KM_HID_CONS_DESC_LEN    25U
#define KM_HID_DESC_TOTAL_LEN   25U /* 9 (IF) + 9 (HID) + 7 (EP) */

/* High-Speed bInterval=4 -> 2^(4-1)=8 microframes = 1 ms; Full-Speed bInterval=1 -> 1 ms. */
#define KM_UAC_INTERVAL_HS      0x04U
#define KM_UAC_INTERVAL_FS      0x01U
#define KM_HID_INTERVAL_HS      0x04U
#define KM_HID_INTERVAL_FS      0x01U

#define KM_AUDIO_AC_SIZ (AUDIO_SIZEOF_AC_HEADER_DESC(1) +                             \
                         AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +                        \
                         AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(KM_AUDIO_IN_CH_NUM, 1) +   \
                         AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC)

#define KM_CONFIG_TOTAL_LEN (9U +                                                     \
                             AUDIO_AC_DESCRIPTOR_LEN(1) +                             \
                             AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +                    \
                             AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(KM_AUDIO_IN_CH_NUM, 1) + \
                             AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC +                   \
                             AUDIO_AS_DESCRIPTOR_LEN(1) +                             \
                             KM_HID_DESC_TOTAL_LEN +                                  \
                             KM_HID_DESC_TOTAL_LEN)

static const uint8_t s_device_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01,
                               KEY_MATE_USB_VID, KEY_MATE_USB_PID, KEY_MATE_USB_BCD, 0x01)
};

static const uint8_t s_device_qualifier_descriptor[] = {
    0x0A,
    USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
    0x00, 0x02,
    0xEF, 0x02, 0x01,
    0x40,
    0x01,
    0x00,
};

/* Custom HID Keyboard Interface + HID (bCountryCode=0x21 US) + EP IN descriptor (25 bytes). */
#define KM_HID_KBD_DESC_INIT(intf_num, report_len, ep_in, ep_mps, interval)                  \
    0x09, USB_DESCRIPTOR_TYPE_INTERFACE, (intf_num), 0x00, 0x01, 0x03, 0x01, 0x01, 0x00,     \
    0x09, HID_DESCRIPTOR_TYPE_HID, 0x11, 0x01, 0x21, 0x01, 0x22, WBVAL(report_len),          \
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT, (ep_in), 0x03, WBVAL(ep_mps), (interval)

/* Independent HID Consumer Control Interface + HID + EP IN descriptor (25 bytes). */
#define KM_HID_CONS_DESC_INIT(intf_num, report_len, ep_in, ep_mps, interval)                 \
    0x09, USB_DESCRIPTOR_TYPE_INTERFACE, (intf_num), 0x00, 0x01, 0x03, 0x00, 0x00, 0x00,     \
    0x09, HID_DESCRIPTOR_TYPE_HID, 0x11, 0x01, 0x00, 0x01, 0x22, WBVAL(report_len),          \
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT, (ep_in), 0x03, WBVAL(ep_mps), (interval)

#define KM_BUILD_CONFIG_DESC(uac_interval, hid_interval)                                     \
    USB_CONFIG_DESCRIPTOR_INIT(KM_CONFIG_TOTAL_LEN, KM_INTF_COUNT, 0x01,                     \
                               USB_CONFIG_BUS_POWERED, KM_USBD_MAX_POWER_MA),                \
    AUDIO_AC_DESCRIPTOR_INIT(KM_INTF_AUDIO_CTRL, 0x02, KM_AUDIO_AC_SIZ, 0x00,                \
                             KM_INTF_AUDIO_STREAM),                                          \
    AUDIO_AC_INPUT_TERMINAL_DESCRIPTOR_INIT(0x01, AUDIO_INTERM_MIC,                          \
                                            KM_AUDIO_IN_CH_NUM, KM_AUDIO_INPUT_CH_MAP),      \
    AUDIO_AC_FEATURE_UNIT_DESCRIPTOR_INIT(KM_AUDIO_IN_FU_ID, 0x01, 0x01,                     \
                                          KM_AUDIO_INPUT_CTRL),                              \
    AUDIO_AC_OUTPUT_TERMINAL_DESCRIPTOR_INIT(0x03, AUDIO_TERMINAL_STREAMING,                 \
                                             KM_AUDIO_IN_FU_ID),                             \
    AUDIO_AS_DESCRIPTOR_INIT(KM_INTF_AUDIO_STREAM, 0x03, KM_AUDIO_IN_CH_NUM,                 \
                             KM_AUDIO_FRAME_BYTES, KM_AUDIO_RES_BITS,                        \
                             KM_AUDIO_IN_EP, 0x05, KEY_MATE_UAC_ISO_EP_MPS, (uac_interval),  \
                             AUDIO_SAMPLE_FREQ_3B(KEY_MATE_SAMPLE_RATE_HZ)),                 \
    KM_HID_KBD_DESC_INIT(KM_INTF_HID_KBD, KM_HID_REPORT_DESC_LEN,                            \
                         KM_HID_IN_EP, KM_HID_EP_MPS, (hid_interval)),                       \
    KM_HID_CONS_DESC_INIT(KM_INTF_HID_CONS, KM_HID_CONS_DESC_LEN,                            \
                          KM_HID_CONS_IN_EP, KM_HID_CONS_EP_MPS, (hid_interval))

static const uint8_t s_config_desc_hs[] = {
    KM_BUILD_CONFIG_DESC(KM_UAC_INTERVAL_HS, KM_HID_INTERVAL_HS)
};

static const uint8_t s_config_desc_fs[] = {
    KM_BUILD_CONFIG_DESC(KM_UAC_INTERVAL_FS, KM_HID_INTERVAL_FS)
};

_Static_assert(sizeof(s_config_desc_hs) == KM_CONFIG_TOTAL_LEN, "HS config descriptor length mismatch");
_Static_assert(sizeof(s_config_desc_fs) == KM_CONFIG_TOTAL_LEN, "FS config descriptor length mismatch");

/* Standard Boot Keyboard Report Descriptor (8-byte report, Usage Max 0x73 to cover F13..F24). */
static const uint8_t s_hid_kbd_report_desc[KM_HID_REPORT_DESC_LEN] = {
    0x05, 0x01, /* USAGE_PAGE (Generic Desktop) */
    0x09, 0x06, /* USAGE (Keyboard) */
    0xA1, 0x01, /* COLLECTION (Application) */
    0x05, 0x07, /*   USAGE_PAGE (Keyboard/Keypad) */
    0x19, 0xE0, /*   USAGE_MINIMUM (Left Control) */
    0x29, 0xE7, /*   USAGE_MAXIMUM (Right GUI) */
    0x15, 0x00, /*   LOGICAL_MINIMUM (0) */
    0x25, 0x01, /*   LOGICAL_MAXIMUM (1) */
    0x75, 0x01, /*   REPORT_SIZE (1) */
    0x95, 0x08, /*   REPORT_COUNT (8) */
    0x81, 0x02, /*   INPUT (Data,Var,Abs) */
    0x95, 0x01, /*   REPORT_COUNT (1) */
    0x75, 0x08, /*   REPORT_SIZE (8) */
    0x81, 0x03, /*   INPUT (Const,Var,Abs) */
    0x95, 0x05, /*   REPORT_COUNT (5) */
    0x75, 0x01, /*   REPORT_SIZE (1) */
    0x05, 0x08, /*   USAGE_PAGE (LEDs) */
    0x19, 0x01, /*   USAGE_MINIMUM (Num Lock) */
    0x29, 0x05, /*   USAGE_MAXIMUM (Kana) */
    0x91, 0x02, /*   OUTPUT (Data,Var,Abs) */
    0x95, 0x01, /*   REPORT_COUNT (1) */
    0x75, 0x03, /*   REPORT_SIZE (3) */
    0x91, 0x03, /*   OUTPUT (Const,Var,Abs) */
    0x95, 0x06, /*   REPORT_COUNT (6) */
    0x75, 0x08, /*   REPORT_SIZE (8) */
    0x15, 0x00, /*   LOGICAL_MINIMUM (0) */
    0x25, 0x73, /*   LOGICAL_MAXIMUM (115: covers F13..F24) */
    0x05, 0x07, /*   USAGE_PAGE (Keyboard/Keypad) */
    0x19, 0x00, /*   USAGE_MINIMUM (0) */
    0x29, 0x73, /*   USAGE_MAXIMUM (F24) */
    0x81, 0x00, /*   INPUT (Data,Array,Abs) */
    0xC0        /* END_COLLECTION */
};

/* Standard 16-bit HID Consumer Control Report Descriptor (2-byte report, no Report ID). */
static const uint8_t s_hid_cons_report_desc[KM_HID_CONS_DESC_LEN] = {
    0x05, 0x0C,       /* USAGE_PAGE (Consumer Devices) */
    0x09, 0x01,       /* USAGE (Consumer Control) */
    0xA1, 0x01,       /* COLLECTION (Application) */
    0x15, 0x00,       /*   LOGICAL_MINIMUM (0) */
    0x26, 0xFF, 0x03, /*   LOGICAL_MAXIMUM (0x03FF) */
    0x19, 0x00,       /*   USAGE_MINIMUM (0x0000) */
    0x2A, 0xFF, 0x03, /*   USAGE_MAXIMUM (0x03FF) */
    0x75, 0x10,       /*   REPORT_SIZE (16) */
    0x95, 0x01,       /*   REPORT_COUNT (1) */
    0x81, 0x00,       /*   INPUT (Data,Array,Abs) */
    0xC0              /* END_COLLECTION */
};

static const char *s_string_descriptors[] = {
    (const char[]){ 0x09, 0x04 }, /* 0: English (US) */
    "Beken",                      /* 1: Manufacturer */
    "BK-KeyMate",                 /* 2: Product */
    "KM7259-0001",                /* 3: Serial */
};

static const uint8_t *km_device_desc_cb(uint8_t speed)
{
    (void)speed;
    return s_device_descriptor;
}

static const uint8_t *km_config_desc_cb(uint8_t speed)
{
    return (speed == USB_SPEED_HIGH) ? s_config_desc_hs : s_config_desc_fs;
}

static const uint8_t *km_other_speed_desc_cb(uint8_t speed)
{
    return (speed == USB_SPEED_HIGH) ? s_config_desc_fs : s_config_desc_hs;
}

static const uint8_t *km_device_qual_cb(uint8_t speed)
{
    (void)speed;
    return s_device_qualifier_descriptor;
}

static const char *km_string_desc_cb(uint8_t speed, uint8_t index)
{
    (void)speed;
    if (index >= (sizeof(s_string_descriptors) / sizeof(s_string_descriptors[0]))) {
        return NULL;
    }
    return s_string_descriptors[index];
}

static const struct usb_descriptor s_km_descriptor = {
    .device_descriptor_callback = km_device_desc_cb,
    .config_descriptor_callback = km_config_desc_cb,
    .other_speed_descriptor_callback = km_other_speed_desc_cb,
    .device_quality_descriptor_callback = km_device_qual_cb,
    .string_descriptor_callback = km_string_desc_cb,
};

static struct usbd_interface s_intf_ac;
static struct usbd_interface s_intf_as;
static struct usbd_interface s_intf_hid;
static struct usbd_interface s_intf_hid_cons;

static struct audio_entity_info s_audio_entities[] = {
    {
        .bEntityId = KM_AUDIO_IN_FU_ID,
        .bDescriptorSubtype = AUDIO_CONTROL_FEATURE_UNIT,
        .ep = KM_AUDIO_IN_EP,
    },
};

USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX static int16_t s_iso_tx_buf[KEY_MATE_UAC_ISO_EP_MPS / sizeof(int16_t)];
USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX static uint8_t s_hid_tx_buf[KM_HID_EP_MPS];
USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX static uint8_t s_hid_cons_tx_buf[KM_HID_CONS_EP_MPS];

static key_mate_audio_sync_t *s_audio_sync = NULL;
static usb_key_mate_led_cb_t  s_led_cb = NULL;
static volatile key_mate_audio_src_t s_audio_src = KEY_MATE_AUDIO_SRC_TONE;
static volatile bool s_inited = false;
static volatile bool s_configured = false;
static volatile bool s_suspended = false;
static volatile bool s_audio_open = false;
static volatile bool s_host_muted = false;
static volatile bool s_local_muted = false;
static volatile int  s_host_volume_db = 0;
static volatile uint32_t s_sample_rate_hz = KEY_MATE_SAMPLE_RATE_HZ;
static volatile bool s_hid_busy = false;
static volatile bool s_hid_tap_active = false;
static volatile bool s_kbd_dirty = false;
static uint8_t       s_kbd_live_state[KM_HID_EP_MPS] = {0};
static uint8_t       s_kbd_pending[KM_HID_EP_MPS] = {0};
static volatile bool s_cons_busy = false;
static volatile bool s_cons_dirty = false;
static uint16_t      s_cons_pending = 0U;
static volatile bool s_iso_in_flight = false;

static volatile uint32_t s_reset_count = 0;
static volatile uint32_t s_configured_count = 0;
static volatile uint32_t s_suspend_count = 0;
static volatile uint32_t s_resume_count = 0;
static volatile uint32_t s_open_count = 0;
static volatile uint32_t s_close_count = 0;
static volatile uint32_t s_iso_cb_count = 0;
static volatile uint32_t s_iso_err_count = 0;
static volatile uint32_t s_iso_recoveries = 0;
static volatile uint32_t s_hid_tx_count = 0;
static volatile uint32_t s_hid_err_count = 0;
static volatile uint32_t s_hid_cons_tx_count = 0;
static volatile uint32_t s_hid_led_rx_count = 0;
static volatile uint8_t  s_kbd_led_mask = 0;

static uint32_t s_last_poll_iso_cb = 0;
static uint32_t s_stall_ticks = 0;

static bool effective_muted(void)
{
    return s_host_muted || s_local_muted;
}

static bool kick_iso_in_packet(void)
{
    if (!s_audio_open || !s_configured || s_suspended || s_audio_sync == NULL || s_iso_in_flight) {
        return false;
    }

    uint32_t nbytes;
    if (s_audio_src == KEY_MATE_AUDIO_SRC_RING) {
        nbytes = key_mate_audio_sync_pop_iso_packet(s_audio_sync, s_iso_tx_buf, effective_muted());
    } else {
        nbytes = key_mate_audio_sync_fill_test_tone(s_audio_sync, s_iso_tx_buf, effective_muted());
    }

    if (nbytes == 0U || nbytes > KEY_MATE_UAC_ISO_EP_MPS) {
        nbytes = KEY_MATE_NOM_PKT_SAMPLES * (uint32_t)sizeof(int16_t);
        memset(s_iso_tx_buf, 0, nbytes);
    }

    s_iso_in_flight = true;
    int rc = usbd_ep_start_write(KM_BUS_ID, KM_AUDIO_IN_EP, (const uint8_t *)s_iso_tx_buf, nbytes);
    if (rc == 0) {
        return true;
    }
    /* rc == -3 means TXRDY is already armed in MUSB FIFO waiting for host ISO IN token. */
    if (rc != -3) {
        s_iso_in_flight = false;
        s_iso_err_count++;
    }
    return false;
}

static void km_audio_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;
    (void)nbytes;
    s_iso_cb_count++;
    s_iso_in_flight = false;
    if (s_audio_open && s_configured && !s_suspended) {
        (void)kick_iso_in_packet();
    }
}

static void km_hid_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;
    (void)nbytes;
    s_hid_tx_count++;

    if (s_kbd_dirty && !s_hid_tap_active && s_configured && !s_suspended) {
        memcpy(s_hid_tx_buf, s_kbd_pending, KM_HID_EP_MPS);
        s_kbd_dirty = false;
        int rc = usbd_ep_start_write(KM_BUS_ID, KM_HID_IN_EP, s_hid_tx_buf, KM_HID_EP_MPS);
        if (rc == 0) {
            return;
        }
        s_hid_err_count++;
    }
    s_hid_busy = false;
}

static void km_hid_cons_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;
    (void)nbytes;
    s_hid_cons_tx_count++;

    if (s_cons_dirty && s_configured && !s_suspended) {
        uint16_t u = s_cons_pending;
        s_cons_dirty = false;
        s_hid_cons_tx_buf[0] = (uint8_t)(u & 0xFFU);
        s_hid_cons_tx_buf[1] = (uint8_t)((u >> 8) & 0xFFU);
        int rc = usbd_ep_start_write(KM_BUS_ID, KM_HID_CONS_IN_EP, s_hid_cons_tx_buf, 2U);
        if (rc == 0) {
            return;
        }
        s_hid_err_count++;
    }
    s_cons_busy = false;
}

static struct usbd_endpoint s_ep_audio_in = {
    .ep_addr = KM_AUDIO_IN_EP,
    .ep_cb = km_audio_in_cb,
};

static struct usbd_endpoint s_ep_hid_in = {
    .ep_addr = KM_HID_IN_EP,
    .ep_cb = km_hid_in_cb,
};

static struct usbd_endpoint s_ep_hid_cons_in = {
    .ep_addr = KM_HID_CONS_IN_EP,
    .ep_cb = km_hid_cons_in_cb,
};

static void km_usbd_event_handler(uint8_t busid, uint8_t event)
{
    (void)busid;
    switch (event) {
        case USBD_EVENT_RESET:
            s_reset_count++;
            s_configured = false;
            s_suspended = false;
            s_audio_open = false;
            s_iso_in_flight = false;
            s_hid_busy = false;
            s_kbd_dirty = false;
            s_cons_busy = false;
            s_cons_dirty = false;
            break;
        case USBD_EVENT_CONFIGURED:
            s_configured_count++;
            s_configured = true;
            s_suspended = false;
            s_audio_open = false;
            s_iso_in_flight = false;
            s_hid_busy = false;
            s_kbd_dirty = false;
            s_cons_busy = false;
            s_cons_dirty = false;
            break;
        case USBD_EVENT_SUSPEND:
            s_suspend_count++;
            s_suspended = true;
            s_hid_busy = false;
            s_cons_busy = false;
            break;
        case USBD_EVENT_RESUME:
            s_resume_count++;
            s_suspended = false;
            if (s_audio_open && s_configured && !s_iso_in_flight) {
                (void)kick_iso_in_packet();
            }
            break;
        case USBD_EVENT_DISCONNECTED:
            s_configured = false;
            s_suspended = false;
            s_audio_open = false;
            s_iso_in_flight = false;
            s_hid_busy = false;
            s_kbd_dirty = false;
            s_cons_busy = false;
            s_cons_dirty = false;
            break;
        default:
            break;
    }
}

/* CherryUSB HID EP0 SET_REPORT callback (PC CapsLock/NumLock/ScrollLock LED sync). */
void usbd_hid_set_report(uint8_t busid, uint8_t intf, uint8_t report_id,
                         uint8_t report_type, uint8_t *report, uint32_t report_len)
{
    (void)report_id;
    if (busid != KM_BUS_ID || intf != KM_INTF_HID_KBD || report == NULL || report_len < 1U) {
        return;
    }
    /* HID Output Report = 0x02 (some hosts omit report_type check when intf is Boot KBD) */
    if (report_type == 0x02U || report_type == 0x00U) {
        uint8_t led = report[0];
        s_kbd_led_mask = led;
        s_hid_led_rx_count++;
        if (s_led_cb != NULL) {
            s_led_cb(led);
        }
    }
}

/* CherryUSB UAC1 callbacks (override __WEAK defaults in usbd_audio.c). */
void usbd_audio_open(uint8_t busid, uint8_t intf)
{
    (void)busid;
    if (intf != KM_INTF_AUDIO_STREAM) {
        return;
    }
    s_open_count++;
    s_audio_open = true;
    s_iso_in_flight = false;
    s_stall_ticks = 0;
    if (s_audio_src == KEY_MATE_AUDIO_SRC_RING && s_audio_sync != NULL) {
        key_mate_audio_sync_flush_consumer(s_audio_sync);
    }
    (void)kick_iso_in_packet();
}

void usbd_audio_close(uint8_t busid, uint8_t intf)
{
    (void)busid;
    if (intf != KM_INTF_AUDIO_STREAM) {
        return;
    }
    s_close_count++;
    s_audio_open = false;
    s_iso_in_flight = false;
}

void usbd_audio_set_mute(uint8_t busid, uint8_t ep, uint8_t ch, bool mute)
{
    (void)busid;
    (void)ch;
    if (ep == KM_AUDIO_IN_EP) {
        s_host_muted = mute;
    }
}

bool usbd_audio_get_mute(uint8_t busid, uint8_t ep, uint8_t ch)
{
    (void)busid;
    (void)ch;
    if (ep == KM_AUDIO_IN_EP) {
        return s_host_muted;
    }
    return false;
}

void usbd_audio_set_volume(uint8_t busid, uint8_t ep, uint8_t ch, int volume_db)
{
    (void)busid;
    (void)ch;
    if (ep == KM_AUDIO_IN_EP) {
        s_host_volume_db = volume_db;
    }
}

int usbd_audio_get_volume(uint8_t busid, uint8_t ep, uint8_t ch)
{
    (void)busid;
    (void)ch;
    if (ep == KM_AUDIO_IN_EP) {
        return s_host_volume_db;
    }
    return 0;
}

void usbd_audio_set_sampling_freq(uint8_t busid, uint8_t ep, uint32_t sampling_freq)
{
    (void)busid;
    if (ep == KM_AUDIO_IN_EP && sampling_freq == KEY_MATE_SAMPLE_RATE_HZ) {
        s_sample_rate_hz = sampling_freq;
    }
}

uint32_t usbd_audio_get_sampling_freq(uint8_t busid, uint8_t ep)
{
    (void)busid;
    if (ep == KM_AUDIO_IN_EP) {
        return s_sample_rate_hz;
    }
    return 0U;
}

int usb_key_mate_init(key_mate_audio_sync_t *audio_sync)
{
    if (audio_sync == NULL) {
        return -1;
    }
    if (s_inited) {
        return 0;
    }

    s_audio_sync = audio_sync;
    s_configured = false;
    s_suspended = false;
    s_audio_open = false;
    s_host_muted = false;
    s_hid_busy = false;
    s_last_poll_iso_cb = 0;
    s_stall_ticks = 0;

    usbd_desc_register(KM_BUS_ID, &s_km_descriptor);
    usbd_add_interface(KM_BUS_ID, usbd_audio_init_intf(KM_BUS_ID, &s_intf_ac, 0x0100, s_audio_entities, 1));
    usbd_add_interface(KM_BUS_ID, usbd_audio_init_intf(KM_BUS_ID, &s_intf_as, 0x0100, s_audio_entities, 1));
    usbd_add_endpoint(KM_BUS_ID, &s_ep_audio_in);

    usbd_add_interface(KM_BUS_ID, usbd_hid_init_intf(KM_BUS_ID, &s_intf_hid,
                                                     s_hid_kbd_report_desc, KM_HID_REPORT_DESC_LEN));
    usbd_add_endpoint(KM_BUS_ID, &s_ep_hid_in);

    usbd_add_interface(KM_BUS_ID, usbd_hid_init_intf(KM_BUS_ID, &s_intf_hid_cons,
                                                     s_hid_cons_report_desc, KM_HID_CONS_DESC_LEN));
    usbd_add_endpoint(KM_BUS_ID, &s_ep_hid_cons_in);

    if (usbd_initialize(KM_BUS_ID, SOC_USB_HS_BASE, km_usbd_event_handler) != 0) {
        return -2;
    }

    s_inited = true;
    return 0;
}

void usb_key_mate_deinit(void)
{
    if (!s_inited) {
        return;
    }
    s_audio_open = false;
    s_configured = false;
    s_inited = false;
    (void)usbd_deinitialize(KM_BUS_ID);
}

void usb_key_mate_connect(bool enable)
{
    if (!s_inited) {
        return;
    }
    if (!enable) {
        s_audio_open = false;
        s_configured = false;
    }
    usbd_soft_connect(KM_BUS_ID, enable ? 1U : 0U);
}

void usb_key_mate_set_led_cb(usb_key_mate_led_cb_t cb)
{
    s_led_cb = cb;
}

void usb_key_mate_set_audio_source(key_mate_audio_src_t src)
{
    s_audio_src = src;
}

void usb_key_mate_set_local_mute(bool muted)
{
    s_local_muted = muted;
}

bool usb_key_mate_is_effective_muted(void)
{
    return effective_muted();
}

static int send_hid_report_buf_sync(const uint8_t report[KM_HID_EP_MPS])
{
    if (!s_inited || !s_configured || s_suspended) {
        return -1;
    }

    uint32_t wait_ms = 0;
    while (s_hid_busy && wait_ms < 50U) {
        rtos_delay_milliseconds(1);
        wait_ms++;
    }
    if (s_hid_busy) {
        s_hid_err_count++;
        return -2;
    }

    memcpy(s_hid_tx_buf, report, KM_HID_EP_MPS);
    s_hid_busy = true;
    int rc = usbd_ep_start_write(KM_BUS_ID, KM_HID_IN_EP, s_hid_tx_buf, KM_HID_EP_MPS);
    if (rc != 0) {
        s_hid_busy = false;
        s_hid_err_count++;
        return -3;
    }

    wait_ms = 0;
    while (s_hid_busy && wait_ms < 50U) {
        rtos_delay_milliseconds(1);
        wait_ms++;
    }
    if (s_hid_busy) {
        s_hid_busy = false;
        s_hid_err_count++;
        return -4;
    }
    return 0;
}

int usb_key_mate_hid_tap(uint8_t modifier, uint8_t keycode, uint32_t hold_ms)
{
    if (!s_inited || !s_configured || s_suspended) {
        return -1;
    }

    s_hid_tap_active = true;
    uint8_t press[KM_HID_EP_MPS] = {0};
    press[0] = modifier;
    press[2] = keycode;

    int rc = send_hid_report_buf_sync(press);
    if (rc == 0) {
        if (hold_ms > 0U) {
            rtos_delay_milliseconds(hold_ms);
        }
        uint8_t restore[KM_HID_EP_MPS];
        uint32_t flags = rtos_enter_critical();
        memcpy(restore, s_kbd_live_state, KM_HID_EP_MPS);
        rtos_exit_critical(flags);
        rc = send_hid_report_buf_sync(restore);
    }

    bool flush_pending = false;
    uint32_t flags = rtos_enter_critical();
    s_hid_tap_active = false;
    if (s_kbd_dirty && !s_hid_busy && s_configured && !s_suspended) {
        memcpy(s_hid_tx_buf, s_kbd_pending, KM_HID_EP_MPS);
        s_kbd_dirty = false;
        s_hid_busy = true;
        flush_pending = true;
    }
    rtos_exit_critical(flags);

    if (flush_pending) {
        if (usbd_ep_start_write(KM_BUS_ID, KM_HID_IN_EP, s_hid_tx_buf, KM_HID_EP_MPS) != 0) {
            s_hid_busy = false;
            s_hid_err_count++;
        }
    }
    return rc;
}

int usb_key_mate_hid_send_kbd_report(const uint8_t report[8])
{
    if (report == NULL) {
        return -1;
    }

    uint32_t flags = rtos_enter_critical();
    memcpy(s_kbd_live_state, report, KM_HID_EP_MPS);
    if (!s_inited || !s_configured || s_suspended) {
        rtos_exit_critical(flags);
        return -1;
    }
    memcpy(s_kbd_pending, report, KM_HID_EP_MPS);
    if (s_hid_busy || s_hid_tap_active) {
        s_kbd_dirty = true;
        rtos_exit_critical(flags);
        return 0;
    }
    memcpy(s_hid_tx_buf, report, KM_HID_EP_MPS);
    s_kbd_dirty = false;
    s_hid_busy = true;
    rtos_exit_critical(flags);

    int rc = usbd_ep_start_write(KM_BUS_ID, KM_HID_IN_EP, s_hid_tx_buf, KM_HID_EP_MPS);
    if (rc != 0) {
        s_hid_busy = false;
        s_hid_err_count++;
        return -2;
    }
    return 0;
}

int usb_key_mate_hid_send_consumer(uint16_t usage)
{
    uint32_t flags = rtos_enter_critical();
    if (!s_inited || !s_configured || s_suspended) {
        rtos_exit_critical(flags);
        return -1;
    }
    s_cons_pending = usage;
    if (s_cons_busy) {
        s_cons_dirty = true;
        rtos_exit_critical(flags);
        return 0;
    }
    s_hid_cons_tx_buf[0] = (uint8_t)(usage & 0xFFU);
    s_hid_cons_tx_buf[1] = (uint8_t)((usage >> 8) & 0xFFU);
    s_cons_dirty = false;
    s_cons_busy = true;
    rtos_exit_critical(flags);

    int rc = usbd_ep_start_write(KM_BUS_ID, KM_HID_CONS_IN_EP, s_hid_cons_tx_buf, 2U);
    if (rc != 0) {
        s_cons_busy = false;
        s_hid_err_count++;
        return -2;
    }
    return 0;
}

void usb_key_mate_poll(void)
{
    if (!s_inited || !s_configured || s_suspended || !s_audio_open) {
        s_stall_ticks = 0;
        s_last_poll_iso_cb = s_iso_cb_count;
        return;
    }

    uint32_t cur = s_iso_cb_count;
    if (cur == s_last_poll_iso_cb) {
        s_stall_ticks++;
        if (s_stall_ticks >= 3U) { /* ~60 ms without ISO completion -> re-arm if FIFO idle */
            s_stall_ticks = 0;
            if (kick_iso_in_packet()) {
                s_iso_recoveries++;
            }
        }
    } else {
        s_stall_ticks = 0;
        s_last_poll_iso_cb = cur;
    }
}

void usb_key_mate_get_status(usb_key_mate_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->inited = s_inited;
    out->configured = s_configured;
    out->suspended = s_suspended;
    out->audio_open = s_audio_open;
    out->host_muted = s_host_muted;
    out->local_muted = s_local_muted;
    out->host_volume_db = s_host_volume_db;
    out->sample_rate_hz = s_sample_rate_hz;
    out->reset_count = s_reset_count;
    out->configured_count = s_configured_count;
    out->suspend_count = s_suspend_count;
    out->resume_count = s_resume_count;
    out->open_count = s_open_count;
    out->close_count = s_close_count;
    out->iso_cb_count = s_iso_cb_count;
    out->iso_err_count = s_iso_err_count;
    out->iso_recoveries = s_iso_recoveries;
    out->hid_tx_count = s_hid_tx_count;
    out->hid_err_count = s_hid_err_count;
    out->hid_cons_tx_count = s_hid_cons_tx_count;
    out->hid_led_rx_count = s_hid_led_rx_count;
    out->kbd_led_mask = s_kbd_led_mask;
    if (s_audio_sync != NULL) {
        key_mate_audio_sync_get_stats(s_audio_sync, &out->audio);
    }
}
