/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_ncm.h"

#include <string.h>

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)rd_le16(p) | ((uint32_t)rd_le16(p + 2) << 16);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    wr_le16(p, (uint16_t)(v & 0xFFFFU));
    wr_le16(p + 2, (uint16_t)((v >> 16) & 0xFFFFU));
}

bool bk_cp_ncm_discover(const uint8_t *config_desc, size_t len, bk_cp_ncm_desc_t *out)
{
    if (config_desc == NULL || out == NULL || len < 9U) {
        return false;
    }

    memset(out, 0, sizeof(*out));

    bool have_best = false;
    /* Prefer interrupt-EP (tether-style) NCM: matches the path that actually
     * carried RTSP on device. 0-EP "CarPlay" NCM is kept as fallback only. */
    bool best_has_notify = false;

    bool has_ctrl = false;
    bool in_ctrl = false;
    bool has_union_data = false;
    uint8_t union_data_intf = 0;
    bk_cp_ncm_desc_t cur;
    memset(&cur, 0, sizeof(cur));

    bool in_data = false;
    uint8_t cur_intf = 0;
    uint8_t cur_alt = 0;
    uint8_t data_ep_in = 0;
    uint8_t data_ep_out = 0;
    uint16_t data_in_mps = 0;
    uint16_t data_out_mps = 0;

    size_t pos = 0;
    while (pos + 2U <= len) {
        uint8_t dlen = config_desc[pos];
        uint8_t dtype = config_desc[pos + 1U];
        if (dlen < 2U || pos + dlen > len) {
            break;
        }
        const uint8_t *d = config_desc + pos;

        if (dtype == 0x04U && dlen >= 9U) { /* INTERFACE */
            /* Commit previous data altsetting if it had both bulk IN & OUT */
            if (in_data && data_ep_in != 0U && data_ep_out != 0U && cur.ep_in == 0U) {
                cur.data_intf = cur_intf;
                cur.data_alt = cur_alt;
                cur.ep_in = data_ep_in;
                cur.ep_out = data_ep_out;
                cur.in_mps = data_in_mps;
                cur.out_mps = data_out_mps;
                bool has_notify = (cur.ep_notify != 0U);
                if (!have_best || (has_notify && !best_has_notify)) {
                    *out = cur;
                    have_best = true;
                    best_has_notify = has_notify;
                }
            }

            cur_intf = d[2];
            cur_alt = d[3];
            uint8_t cls = d[5];
            uint8_t sub = d[6];
            in_ctrl = false;
            in_data = false;
            data_ep_in = 0;
            data_ep_out = 0;
            data_in_mps = 0;
            data_out_mps = 0;

            if (cls == 0x02U && sub == 0x0DU) {
                /* CDC-NCM Control Interface (Apple Config 6: INT-EP tether + 0-EP). */
                has_ctrl = true;
                in_ctrl = true;
                has_union_data = false;
                union_data_intf = 0;
                memset(&cur, 0, sizeof(cur));
                cur.control_intf = cur_intf;
            } else if (has_ctrl && cls == 0x0AU) {
                /* CDC-Data Interface */
                if (!has_union_data || cur_intf == union_data_intf) {
                    in_data = true;
                }
            }
        } else if (dtype == 0x24U && in_ctrl && dlen >= 3U) { /* CS_INTERFACE */
            uint8_t subtype = d[2];
            if (subtype == 0x06U && dlen >= 5U) {
                /* Union Functional Descriptor: bControlInterface=d[3], bSubordinateInterface0=d[4] */
                if (d[3] == cur.control_intf) {
                    union_data_intf = d[4];
                    has_union_data = true;
                }
            } else if (subtype == 0x0FU && dlen >= 4U) {
                /* Ethernet Networking Functional Descriptor: iMACAddress=d[3] */
                cur.mac_string_idx = d[3];
            }
        } else if (dtype == 0x05U && dlen >= 7U) { /* ENDPOINT */
            uint8_t addr = d[2];
            uint8_t attr = (uint8_t)(d[3] & 0x03U);
            uint16_t mps = (uint16_t)(rd_le16(d + 4) & 0x07FFU);
            if (in_ctrl && attr == 0x03U && (addr & 0x80U) != 0U) {
                cur.ep_notify = addr;
                cur.notify_mps = mps;
            } else if (in_data && attr == 0x02U) {
                if ((addr & 0x80U) != 0U) {
                    data_ep_in = addr;
                    data_in_mps = mps;
                } else {
                    data_ep_out = addr;
                    data_out_mps = mps;
                }
            }
        }

        pos += dlen;
    }

    if (in_data && data_ep_in != 0U && data_ep_out != 0U && cur.ep_in == 0U) {
        cur.data_intf = cur_intf;
        cur.data_alt = cur_alt;
        cur.ep_in = data_ep_in;
        cur.ep_out = data_ep_out;
        cur.in_mps = data_in_mps;
        cur.out_mps = data_out_mps;
        bool has_notify = (cur.ep_notify != 0U);
        if (!have_best || (has_notify && !best_has_notify)) {
            *out = cur;
            have_best = true;
            best_has_notify = has_notify;
        }
    }

    return have_best && out->ep_in != 0U && out->ep_out != 0U &&
           out->in_mps > 0U && out->out_mps > 0U;
}

bool bk_cp_usbmux_discover(const uint8_t *config_desc, size_t len, bk_cp_usbmux_desc_t *out)
{
    if (config_desc == NULL || out == NULL || len < 9U) {
        return false;
    }

    memset(out, 0, sizeof(*out));

    bool in_mux = false;
    size_t pos = 0;
    while (pos + 2U <= len) {
        uint8_t dlen = config_desc[pos];
        uint8_t dtype = config_desc[pos + 1U];
        if (dlen < 2U || pos + dlen > len) {
            break;
        }
        const uint8_t *d = config_desc + pos;

        if (dtype == 0x04U && dlen >= 9U) {
            if (in_mux && out->ep_in != 0U && out->ep_out != 0U) {
                return true;
            }
            /* Apple USBMUX interface: class=0xFF, subclass=0xFE, protocol=0x02 */
            if (d[5] == 0xFFU && d[6] == 0xFEU && d[7] == 0x02U) {
                in_mux = true;
                out->intf = d[2];
                out->alt = d[3];
                out->ep_in = 0;
                out->ep_out = 0;
                out->in_mps = 0;
                out->out_mps = 0;
            } else {
                in_mux = false;
            }
        } else if (dtype == 0x05U && in_mux && dlen >= 7U) {
            uint8_t addr = d[2];
            uint8_t attr = (uint8_t)(d[3] & 0x03U);
            uint16_t mps = (uint16_t)(rd_le16(d + 4) & 0x07FFU);
            if (attr == 0x02U) {
                if ((addr & 0x80U) != 0U) {
                    out->ep_in = addr;
                    out->in_mps = mps;
                } else {
                    out->ep_out = addr;
                    out->out_mps = mps;
                }
            }
        }

        pos += dlen;
    }

    return out->ep_in != 0U && out->ep_out != 0U && out->in_mps > 0U && out->out_mps > 0U;
}

bool bk_cp_usb_scan_config(const uint8_t *config_desc, size_t len, bk_cp_usb_endpoints_t *out)
{
    if (config_desc == NULL || out == NULL || len < 9U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (config_desc[0] >= 9U && config_desc[1] == 0x02U) {
        out->config_value = config_desc[5];
    }
    out->has_ncm = bk_cp_ncm_discover(config_desc, len, &out->ncm);
    out->has_usbmux = bk_cp_usbmux_discover(config_desc, len, &out->usbmux);
    return out->has_ncm && out->has_usbmux;
}

size_t bk_cp_ntb16_build(uint8_t *out,
                         size_t capacity,
                         const uint8_t *eth_frame,
                         size_t eth_len,
                         uint16_t sequence,
                         uint16_t usb_mps)
{
    if (out == NULL || eth_frame == NULL || eth_len < 14U || eth_len > 1514U || usb_mps == 0U) {
        return 0;
    }

    size_t block = eth_len + 28U;
    /* Avoid ZLP ambiguity on exact MPS multiple by appending 1 pad byte. */
    size_t wire = block + ((block % usb_mps == 0U) ? 1U : 0U);
    if (capacity < wire || block > 65535U) {
        return 0;
    }

    memset(out, 0, 28U);
    wr_le32(out + 0, 0x484D434EU); /* "NCMH" */
    wr_le16(out + 4, 12U);         /* wHeaderLength */
    wr_le16(out + 6, sequence);    /* wSequence */
    wr_le16(out + 8, (uint16_t)block);
    wr_le16(out + 10, 12U);        /* wNdpIndex */

    wr_le32(out + 12, 0x304D434EU); /* "NCM0" */
    wr_le16(out + 16, 16U);         /* wLength */
    wr_le16(out + 18, 0U);          /* wNextNdpIndex */
    wr_le16(out + 20, 28U);         /* wDatagramIndex[0] */
    wr_le16(out + 22, (uint16_t)eth_len);
    /* Datagram[1] = {0, 0} terminator already zeroed. */

    memcpy(out + 28U, eth_frame, eth_len);
    if (wire > block) {
        out[block] = 0U;
    }
    return wire;
}

bool bk_cp_ntb16_parse(const uint8_t *block,
                       size_t block_len,
                       bk_cp_ntb16_frame_cb_t on_frame,
                       void *ctx)
{
    if (block == NULL || block_len < 28U || block_len > 65535U) {
        return false;
    }
    if (rd_le32(block) != 0x484D434EU || rd_le16(block + 4) != 12U) {
        return false;
    }
    uint16_t declared_len = rd_le16(block + 8);
    if (declared_len < 28U || declared_len > block_len) {
        return false;
    }
    size_t size = declared_len;

    struct {
        uint16_t index;
        uint16_t len;
    } frames[32];
    struct {
        uint16_t start;
        uint16_t end;
    } tables[8];

    size_t count = 0;
    size_t hops = 0;
    size_t next = rd_le16(block + 10);
    if (next == 0U) {
        return false;
    }

    while (next != 0U) {
        if (hops >= 8U || next < 12U || next + 12U > size) {
            return false;
        }
        uint32_t ndp_sig = rd_le32(block + next);
        if (ndp_sig != 0x304D434EU && ndp_sig != 0x314D434EU) { /* "NCM0" or "NCM1" */
            return false;
        }
        size_t ndp_len = rd_le16(block + next + 4);
        if (ndp_len < 12U || (ndp_len % 4U) != 0U || ndp_len > size - next) {
            return false;
        }
        for (size_t i = 0; i < hops; ++i) {
            if (next < tables[i].end && next + ndp_len > tables[i].start) {
                return false;
            }
        }
        tables[hops].start = (uint16_t)next;
        tables[hops].end = (uint16_t)(next + ndp_len);
        hops++;

        bool terminated = false;
        for (size_t pos = next + 8U; pos + 4U <= next + ndp_len; pos += 4U) {
            uint16_t d_idx = rd_le16(block + pos);
            uint16_t d_len = rd_le16(block + pos + 2U);
            if (d_idx == 0U && d_len == 0U) {
                terminated = true;
                break;
            }
            if (d_idx < 12U || d_len < 14U || d_len > 1518U ||
                d_idx > size || d_len > size - d_idx || count >= 32U) {
                return false;
            }
            frames[count].index = d_idx;
            frames[count].len = d_len;
            count++;
        }
        if (!terminated) {
            return false;
        }
        next = rd_le16(block + next + 6U);
    }

    /* Reject any datagram overlapping an NDP table or another datagram. */
    for (size_t i = 0; i < count; ++i) {
        size_t start = frames[i].index;
        size_t end = start + frames[i].len;
        for (size_t j = 0; j < hops; ++j) {
            if (start < tables[j].end && end > tables[j].start) {
                return false;
            }
        }
        for (size_t j = 0; j < i; ++j) {
            size_t j_start = frames[j].index;
            size_t j_end = j_start + frames[j].len;
            if (start < j_end && end > j_start) {
                return false;
            }
        }
    }

    for (size_t i = 0; i < count; ++i) {
        if (on_frame != NULL && !on_frame(block + frames[i].index, frames[i].len, ctx)) {
            return false;
        }
    }
    return true;
}
