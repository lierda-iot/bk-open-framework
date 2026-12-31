/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_lockdown.h"

#include <stdio.h>
#include <string.h>

static bool is_ws(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static const char *find_value_pos(const char *xml, const char *key)
{
    if (xml == NULL || key == NULL || key[0] == '\0') {
        return NULL;
    }
    char needle[96];
    int n = snprintf(needle, sizeof(needle), "<key>%s</key>", key);
    if (n <= 0 || (size_t)n >= sizeof(needle)) {
        return NULL;
    }
    const char *p = strstr(xml, needle);
    if (p == NULL) {
        return NULL;
    }
    p += (size_t)n;
    while (*p != '\0' && is_ws(*p)) {
        ++p;
    }
    return (*p != '\0') ? p : NULL;
}

bool bk_cp_plist_get_text(const char *xml,
                          const char *key,
                          const char *type,
                          char *out,
                          size_t cap)
{
    if (type == NULL || out == NULL || cap == 0U) {
        return false;
    }
    const char *p = find_value_pos(xml, key);
    if (p == NULL) {
        return false;
    }
    char open_tag[32];
    char close_tag[32];
    int on = snprintf(open_tag, sizeof(open_tag), "<%s>", type);
    int cn = snprintf(close_tag, sizeof(close_tag), "</%s>", type);
    if (on <= 0 || cn <= 0 || (size_t)on >= sizeof(open_tag) || (size_t)cn >= sizeof(close_tag)) {
        return false;
    }
    if (strncmp(p, open_tag, (size_t)on) != 0) {
        return false;
    }
    p += (size_t)on;
    const char *end = strstr(p, close_tag);
    if (end == NULL) {
        return false;
    }
    size_t len = (size_t)(end - p);
    if (len >= cap) {
        return false;
    }
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

bool bk_cp_plist_get_bool(const char *xml, const char *key, bool *out)
{
    if (out == NULL) {
        return false;
    }
    const char *p = find_value_pos(xml, key);
    if (p == NULL) {
        return false;
    }
    if (strncmp(p, "<true/>", 7U) == 0 || strncmp(p, "<true />", 8U) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "<false/>", 8U) == 0 || strncmp(p, "<false />", 9U) == 0) {
        *out = false;
        return true;
    }
    return false;
}

bool bk_cp_plist_get_error(const char *xml, char *out, size_t cap)
{
    if (out == NULL || cap == 0U) {
        return false;
    }
    out[0] = '\0';
    if (find_value_pos(xml, "Error") == NULL) {
        return false;
    }
    char buf[65];
    if (!bk_cp_plist_get_text(xml, "Error", "string", buf, sizeof(buf)) || buf[0] == '\0') {
        snprintf(out, cap, "UnrecognizedRemoteError");
        return true;
    }
    for (size_t i = 0; buf[i] != '\0'; ++i) {
        char c = buf[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_';
        if (!ok) {
            snprintf(out, cap, "UnrecognizedRemoteError");
            return true;
        }
    }
    snprintf(out, cap, "%s", buf);
    return true;
}

bool bk_cp_plist_get_uint16(const char *xml, const char *key, uint16_t *out)
{
    if (out == NULL) {
        return false;
    }
    char buf[16];
    if (!bk_cp_plist_get_text(xml, key, "integer", buf, sizeof(buf)) || buf[0] == '\0') {
        return false;
    }
    uint32_t v = 0U;
    for (size_t i = 0; buf[i] != '\0'; ++i) {
        if (buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        v = v * 10U + (uint32_t)(buf[i] - '0');
        if (v > 65535U) {
            return false;
        }
    }
    if (v == 0U) {
        return false;
    }
    *out = (uint16_t)v;
    return true;
}

static size_t bounded_strlen(const char *s, size_t max_len)
{
    size_t i = 0U;
    while (i < max_len && s[i] != '\0') {
        ++i;
    }
    return i;
}

bool bk_cp_pair_record_valid(const bk_cp_pair_record_t *rec)
{
    if (rec == NULL) {
        return false;
    }
    return rec->magic == BK_CP_PAIR_RECORD_MAGIC &&
           rec->trusted <= 1U &&
           bounded_strlen(rec->host_id, sizeof(rec->host_id)) == 36U &&
           bounded_strlen(rec->buid, sizeof(rec->buid)) == 36U &&
           bounded_strlen(rec->root_key, sizeof(rec->root_key)) < sizeof(rec->root_key) &&
           bounded_strlen(rec->root_cert, sizeof(rec->root_cert)) < sizeof(rec->root_cert) &&
           bounded_strlen(rec->host_cert, sizeof(rec->host_cert)) < sizeof(rec->host_cert) &&
           bounded_strlen(rec->device_cert, sizeof(rec->device_cert)) < sizeof(rec->device_cert) &&
           rec->root_key[0] != '\0' &&
           rec->root_cert[0] != '\0';
}

void bk_cp_pair_record_storage_key(const uint8_t phone_key_hash[32], char out_key[16])
{
    static const char k_hex[] = "0123456789abcdef";
    out_key[0] = 'p';
    for (size_t i = 0; i < 7U; ++i) {
        out_key[1U + i * 2U] = k_hex[phone_key_hash[i] >> 4];
        out_key[2U + i * 2U] = k_hex[phone_key_hash[i] & 0x0FU];
    }
    out_key[15] = '\0';
}

void bk_cp_uuid_v4_from_bytes(const uint8_t rand16[16], char out[37])
{
    static const char k_hex[] = "0123456789ABCDEF";
    uint8_t b[16];
    memcpy(b, rand16, 16U);
    b[6] = (uint8_t)((b[6] & 0x0FU) | 0x40U);
    b[8] = (uint8_t)((b[8] & 0x3FU) | 0x80U);
    size_t pos = 0U;
    for (size_t i = 0; i < 16U; ++i) {
        if (i == 4U || i == 6U || i == 8U || i == 10U) {
            out[pos++] = '-';
        }
        out[pos++] = k_hex[b[i] >> 4];
        out[pos++] = k_hex[b[i] & 0x0FU];
    }
    out[pos] = '\0';
}

#define LD_GATE_IDLE     0U
#define LD_GATE_BUSY_BIT 0x80000000U
#define LD_GATE_GEN_MASK 0x7FFFFFFFU

bool bk_cp_ld_gate_start(uint32_t *word, uint32_t gen)
{
    uint32_t masked = gen & LD_GATE_GEN_MASK;
    if (word == NULL || masked == 0U) {
        return false;
    }
    for (;;) {
        uint32_t cur = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        bool create = (cur & LD_GATE_BUSY_BIT) == 0U;
        uint32_t next = create ? LD_GATE_BUSY_BIT
                               : (LD_GATE_BUSY_BIT | masked);
        if (__atomic_compare_exchange_n(word, &cur, next, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return create;
        }
    }
}

uint32_t bk_cp_ld_gate_take(uint32_t *word, uint32_t self_gen)
{
    if (word == NULL) {
        return 0U;
    }
    uint32_t self_masked = self_gen & LD_GATE_GEN_MASK;
    for (;;) {
        uint32_t cur = __atomic_load_n(word, __ATOMIC_ACQUIRE);
        uint32_t pend = cur & LD_GATE_GEN_MASK;
        if (pend != 0U && pend != self_masked) {
            if (__atomic_compare_exchange_n(word, &cur, LD_GATE_BUSY_BIT,
                                            false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return pend;
            }
        } else if (__atomic_compare_exchange_n(word, &cur, LD_GATE_IDLE,
                                               false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return 0U;
        }
    }
}

void bk_cp_ld_gate_abandon(uint32_t *word)
{
    if (word == NULL) {
        return;
    }
    __atomic_store_n(word, LD_GATE_IDLE, __ATOMIC_RELEASE);
}

bool bk_cp_ld_gate_busy(uint32_t word)
{
    return (word & LD_GATE_BUSY_BIT) != 0U;
}

bool bk_cp_pair_save_may_erase(uint32_t nslots, bool only_slot_has_valid_record)
{
    if (nslots < 2U) {
        return nslots == 1U && !only_slot_has_valid_record;
    }
    return true;
}
