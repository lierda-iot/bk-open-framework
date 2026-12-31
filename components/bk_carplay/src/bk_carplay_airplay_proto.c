/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_airplay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t k_app_collection[] = { 0x05, 0x0D, 0x09, 0x04, 0xA1, 0x01 };
static const uint8_t k_finger_prefix[] = {
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02,
    0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x15, 0x00, 0x25, 0x01, 0x09, 0x33, 0x75, 0x01,
    0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
};
static const uint8_t k_x_prefix[] = { 0x05, 0x01, 0x26 };
static const uint8_t k_x_suffix[] = { 0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02 };
static const uint8_t k_y_axis[]   = { 0x26, 0x00, 0x00, 0x09, 0x31, 0x81, 0x02, 0xC0 };

static bool append_bytes(uint8_t *out, size_t cap, size_t *used, const uint8_t *src, size_t n)
{
    if (*used > cap || n > cap - *used) {
        return false;
    }
    memcpy(out + *used, src, n);
    *used += n;
    return true;
}

bool bk_cp_hid_build_touch_descriptor(uint16_t x_max,
                                      uint16_t y_max,
                                      uint8_t *out,
                                      size_t cap,
                                      size_t *out_len)
{
    if (out_len != NULL) {
        *out_len = 0U;
    }
    if (x_max == 0U || y_max == 0U || out == NULL || out_len == NULL ||
        cap < BK_CP_HID_TOUCH_DESCRIPTOR_BYTES) {
        return false;
    }
    size_t used = 0U;
    if (!append_bytes(out, cap, &used, k_app_collection, sizeof(k_app_collection))) {
        return false;
    }
    const uint8_t xm[2] = { (uint8_t)(x_max & 0xFFU), (uint8_t)(x_max >> 8) };
    const uint8_t ym[2] = { (uint8_t)(y_max & 0xFFU), (uint8_t)(y_max >> 8) };
    for (size_t c = 0U; c < 2U; ++c) {
        if (!append_bytes(out, cap, &used, k_finger_prefix, sizeof(k_finger_prefix)) ||
            !append_bytes(out, cap, &used, k_x_prefix, sizeof(k_x_prefix)) ||
            !append_bytes(out, cap, &used, xm, 2U) ||
            !append_bytes(out, cap, &used, k_x_suffix, sizeof(k_x_suffix)) ||
            !append_bytes(out, cap, &used, k_y_axis, sizeof(k_y_axis))) {
            return false;
        }
        out[used - sizeof(k_y_axis) + 1U] = ym[0];
        out[used - sizeof(k_y_axis) + 2U] = ym[1];
    }
    const uint8_t end_col = 0xC0U;
    if (!append_bytes(out, cap, &used, &end_col, 1U) || used != BK_CP_HID_TOUCH_DESCRIPTOR_BYTES) {
        return false;
    }
    *out_len = used;
    return true;
}

void bk_cp_hid_build_touch_report(bool active,
                                  uint16_t x,
                                  uint16_t y,
                                  uint8_t out[BK_CP_HID_TOUCH_REPORT_BYTES])
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, BK_CP_HID_TOUCH_REPORT_BYTES);
    out[0] = 0U;               /* contact 0 ID */
    out[1] = active ? 1U : 0U; /* tip switch */
    out[2] = (uint8_t)(x & 0xFFU);
    out[3] = (uint8_t)(x >> 8);
    out[4] = (uint8_t)(y & 0xFFU);
    out[5] = (uint8_t)(y >> 8);
    out[6] = 1U;               /* contact 1 ID (explicitly released) */
}

bool bk_cp_hid_from_panel_touch(const bk_cp_display_cfg_t *disp_cfg,
                                bool active,
                                uint16_t panel_x,
                                uint16_t panel_y,
                                uint16_t *out_cp_x,
                                uint16_t *out_cp_y,
                                uint8_t out_report[BK_CP_HID_TOUCH_REPORT_BYTES])
{
    bool dragging = active;
    bk_cp_touch_point_t pt;
    memset(&pt, 0, sizeof(pt));
    if (disp_cfg == NULL || !bk_cp_display_map_touch(disp_cfg, panel_x, panel_y, active, &dragging, &pt)) {
        return false;
    }
    if (out_cp_x != NULL) {
        *out_cp_x = pt.x;
    }
    if (out_cp_y != NULL) {
        *out_cp_y = pt.y;
    }
    bk_cp_hid_build_touch_report(active, pt.x, pt.y, out_report);
    return true;
}

static bool ascii_ieq_prefix(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        char a = *s++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) {
            return false;
        }
    }
    return true;
}

int bk_cp_rtsp_parse_request(const uint8_t *buf, size_t len, bk_cp_rtsp_req_t *out)
{
    if (buf == NULL || out == NULL) {
        return -1;
    }
    if (len < 16U) {
        return 0;
    }
    /* Find "\r\n\r\n" */
    size_t hdr_end = 0U;
    for (size_t i = 0U; i + 3U < len; ++i) {
        if (buf[i] == '\r' && buf[i + 1U] == '\n' && buf[i + 2U] == '\r' && buf[i + 3U] == '\n') {
            hdr_end = i + 4U;
            break;
        }
    }
    if (hdr_end == 0U) {
        return (len > 4096U) ? -1 : 0;
    }

    memset(out, 0, sizeof(*out));
    out->header_len = hdr_end;

    /* Parse request line: METHOD SP URI SP RTSP/1.0\r\n */
    const char *p = (const char *)buf;
    const char *line_end = strstr(p, "\r\n");
    if (line_end == NULL || (size_t)(line_end - p) >= hdr_end) {
        return -1;
    }
    const char *sp1 = memchr(p, ' ', (size_t)(line_end - p));
    if (sp1 == NULL) {
        return -1;
    }
    const char *sp2 = memchr(sp1 + 1, ' ', (size_t)(line_end - (sp1 + 1)));
    if (sp2 == NULL) {
        return -1;
    }
    size_t mlen = (size_t)(sp1 - p);
    size_t ulen = (size_t)(sp2 - (sp1 + 1));
    if (mlen == 0U || mlen >= sizeof(out->method) || ulen == 0U || ulen >= sizeof(out->uri)) {
        return -1;
    }
    memcpy(out->method, p, mlen);
    out->method[mlen] = '\0';
    memcpy(out->uri, sp1 + 1, ulen);
    out->uri[ulen] = '\0';

    /* Scan headers for CSeq and Content-Length */
    const char *cur = line_end + 2;
    const char *end = (const char *)buf + hdr_end - 2;
    while (cur < end) {
        const char *nl = strstr(cur, "\r\n");
        if (nl == NULL || nl > end) {
            break;
        }
        if (ascii_ieq_prefix(cur, "cseq:")) {
            out->cseq = (uint32_t)strtoul(cur + 5, NULL, 10);
        } else if (ascii_ieq_prefix(cur, "content-length:")) {
            out->content_length = (size_t)strtoul(cur + 15, NULL, 10);
        }
        cur = nl + 2;
    }

    if (out->content_length > 65536U) {
        return -1;
    }
    out->total_len = out->header_len + out->content_length;
    return (len >= out->total_len) ? 1 : 0;
}

size_t bk_cp_rtsp_format_response(char *out,
                                  size_t cap,
                                  int status_code,
                                  const char *reason,
                                  uint32_t cseq,
                                  const char *content_type,
                                  size_t body_len)
{
    if (out == NULL || cap == 0U || reason == NULL) {
        return 0U;
    }
    int n;
    if (content_type != NULL && content_type[0] != '\0') {
        n = snprintf(out, cap,
                     "RTSP/1.0 %d %s\r\n"
                     "CSeq: %u\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %u\r\n\r\n",
                     status_code, reason, (unsigned)cseq, content_type, (unsigned)body_len);
    } else {
        n = snprintf(out, cap,
                     "RTSP/1.0 %d %s\r\n"
                     "CSeq: %u\r\n"
                     "Content-Length: %u\r\n\r\n",
                     status_code, reason, (unsigned)cseq, (unsigned)body_len);
    }
    if (n <= 0 || (size_t)n >= cap) {
        return 0U;
    }
    return (size_t)n;
}
