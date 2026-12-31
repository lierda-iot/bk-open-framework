/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * BK7259 CherryUSB host hook for Apple iPhone multi-configuration selection.
 * Overrides CherryUSB's __WEAK usbh_get_hport_active_config_index() without
 * modifying CherryUSB core enumeration code.
 */
#include "bk_carplay.h"

#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY

#include <string.h>
#include "bk_port_os.h"
#include "usbh_core.h"

#define CP_SCAN_BUF_SIZE       4096U
#define CP_MODE_QUIET_WINDOW_MS 5000U

static uint8_t s_mode_switch_attempts = 0;
static uint64_t s_last_enum_ms = 0;
static bk_cp_usb_attach_cb_t s_attach_cb = NULL;
static void *s_attach_cb_ctx = NULL;

void bk_carplay_usb_set_attach_cb(bk_cp_usb_attach_cb_t cb, void *ctx)
{
    s_attach_cb = cb;
    s_attach_cb_ctx = ctx;
}

void bk_carplay_usb_reset_mode_retry(void)
{
    s_mode_switch_attempts = 0;
    s_last_enum_ms = 0;
}

static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t s_mode_switch_rsp[32];

static void send_apple_carplay_mode_switch(struct usbh_hubport *hport)
{
    if (hport == NULL || hport->setup == NULL) {
        return;
    }
    if (s_mode_switch_attempts >= 2U) {
        USB_LOG_WRN("CarPlay: Apple 0x52 mode switch retry budget exhausted (wait >5s or replug)\r\n");
        return;
    }
    s_mode_switch_attempts++;

    struct usb_setup_packet *setup = hport->setup;
    setup->bmRequestType = 0xC0U; /* Device-to-host | Vendor | Device (CarPlay-Tab5/DiPlay) */
    setup->bRequest = 0x52U;      /* Apple CarPlay role/config mode switch */
    setup->wValue = 0x0000U;
    setup->wIndex = 0x0004U;      /* Wired CarPlay NCM mode */
    setup->wLength = 0x0001U;

    int ret = usbh_control_transfer(hport, setup, s_mode_switch_rsp);
    USB_LOG_INFO("CarPlay: Apple 0x52 (0xC0 idx=4) mode switch attempt=%u ret=%d rsp=0x%02x\r\n",
                 (unsigned)s_mode_switch_attempts, ret, (unsigned)s_mode_switch_rsp[0]);
}

uint8_t usbh_get_hport_active_config_index(struct usbh_hubport *hport)
{
    if (hport == NULL || hport->device_desc.idVendor != BK_CARPLAY_APPLE_VID) {
        return 0U;
    }

    uint64_t now_ms = bk_port_get_time_ms();
    if (s_last_enum_ms != 0U && (now_ms - s_last_enum_ms) > CP_MODE_QUIET_WINDOW_MS) {
        /* Fresh plug-in after quiet window restores mode-switch retry budget. */
        s_mode_switch_attempts = 0U;
    }
    s_last_enum_ms = now_ms;

    uint8_t num_cfg = hport->device_desc.bNumConfigurations;
    if (num_cfg == 0U) {
        return 0U;
    }

    uint8_t *buf = (uint8_t *)usb_osal_malloc(CP_SCAN_BUF_SIZE);
    if (buf == NULL) {
        USB_LOG_ERR("CarPlay: failed to alloc %uB config scan buffer\r\n",
                    (unsigned)CP_SCAN_BUF_SIZE);
        return 0U;
    }

    uint8_t selected = 0U;
    bool found = false;
    uint8_t *best_buf = (uint8_t *)usb_osal_malloc(CP_SCAN_BUF_SIZE);
    uint16_t best_len = 0U;
    bk_cp_usb_endpoints_t best_eps;
    memset(&best_eps, 0, sizeof(best_eps));

    for (uint8_t idx = 0U; idx < num_cfg; ++idx) {
        struct usb_setup_packet *setup = hport->setup;
        setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
        setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
        setup->wValue = (uint16_t)((USB_DESCRIPTOR_TYPE_CONFIGURATION << 8) | idx);
        setup->wIndex = 0U;
        setup->wLength = USB_SIZEOF_CONFIG_DESC;

        int ret = usbh_control_transfer(hport, setup, buf);
        if (ret < 0) {
            continue;
        }

        uint16_t total_len = ((struct usb_configuration_descriptor *)buf)->wTotalLength;
        if (total_len < USB_SIZEOF_CONFIG_DESC || total_len > CP_SCAN_BUF_SIZE) {
            USB_LOG_WRN("CarPlay: skip config idx=%u with wTotalLength=%u (buf=%u)\r\n",
                        (unsigned)idx, (unsigned)total_len, (unsigned)CP_SCAN_BUF_SIZE);
            continue;
        }

        setup->wLength = total_len;
        ret = usbh_control_transfer(hport, setup, buf);
        if (ret < 0) {
            continue;
        }

        bk_cp_usb_endpoints_t eps;
        if (bk_cp_usb_scan_config(buf, total_len, &eps)) {
            /* Match CarPlay-Tab5: keep scanning and prefer the LAST config with USBMUX+NCM (val=6 on 6-config CarPlay mode). */
            selected = idx;
            found = true;
            best_eps = eps;
            best_len = total_len;
            if (best_buf != NULL) {
                memcpy(best_buf, buf, total_len);
            }
            USB_LOG_INFO("CarPlay: candidate Apple config idx=%u val=%u (USBMUX if=%u, NCM ctrl=%u data=%u/%u)\r\n",
                         (unsigned)idx,
                         (unsigned)eps.config_value,
                         (unsigned)eps.usbmux.intf,
                         (unsigned)eps.ncm.control_intf,
                         (unsigned)eps.ncm.data_intf,
                         (unsigned)eps.ncm.data_alt);
        }
    }

    if (found) {
        s_mode_switch_attempts = 0U;
        USB_LOG_INFO("CarPlay: selected Apple config idx=%u val=%u (USBMUX if=%u, NCM ctrl=%u data=%u/%u)\r\n",
                     (unsigned)selected,
                     (unsigned)best_eps.config_value,
                     (unsigned)best_eps.usbmux.intf,
                     (unsigned)best_eps.ncm.control_intf,
                     (unsigned)best_eps.ncm.data_intf,
                     (unsigned)best_eps.ncm.data_alt);
        if (s_attach_cb != NULL && best_buf != NULL && best_len > 0U) {
            s_attach_cb(hport->device_desc.idVendor,
                        hport->device_desc.idProduct,
                        best_buf,
                        best_len,
                        s_attach_cb_ctx);
        }
    }
    if (best_buf != NULL) {
        usb_osal_free(best_buf);
    }

    usb_osal_free(buf);

    if (!found) {
        USB_LOG_INFO("CarPlay: Apple VID=0x05AC has %u configs without NCM+USBMUX; requesting mode switch\r\n",
                     (unsigned)num_cfg);
        if (s_attach_cb != NULL) {
            s_attach_cb(hport->device_desc.idVendor,
                        hport->device_desc.idProduct,
                        NULL,
                        0U,
                        s_attach_cb_ctx);
        }
        send_apple_carplay_mode_switch(hport);
    }

    return selected;
}

#endif /* CONFIG_USBH_APPLE_CARPLAY */
