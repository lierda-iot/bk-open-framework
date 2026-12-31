/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_http_tiny.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#if BK_OF_TARGET_BUILD

#include <components/log.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <lwip/tcp.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TAG "http_tiny"
#define HLOGI(fmt, ...) BK_LOGI(TAG, fmt "\r\n", ##__VA_ARGS__)
#define HLOGW(fmt, ...) BK_LOGW(TAG, fmt "\r\n", ##__VA_ARGS__)
#define HLOGE(fmt, ...) BK_LOGE(TAG, fmt "\r\n", ##__VA_ARGS__)

static int tiny_entropy_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    if (output == NULL || olen == NULL) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    if (len > 0U && bk_port_get_random(output, len) != BK_OK) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    *olen = len;
    return 0;
}

static bool ci_prefix(const char *s, const char *p)
{
    while (*p != '\0') {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*p)) {
            return false;
        }
        s++;
        p++;
    }
    return true;
}

static bool parse_url(const char *url, bool *out_tls,
                      char *host, size_t host_cap,
                      uint16_t *out_port,
                      char *path, size_t path_cap)
{
    if (url == NULL) {
        return false;
    }
    const char *h = NULL;
    uint16_t def_port = 80U;
    if (ci_prefix(url, "https://")) {
        *out_tls = true;
        h = url + 8;
        def_port = 443U;
    } else if (ci_prefix(url, "http://")) {
        *out_tls = false;
        h = url + 7;
        def_port = 80U;
    } else {
        return false;
    }

    const char *slash = strchr(h, '/');
    const char *host_end = slash ? slash : (h + strlen(h));
    const char *colon = (const char *)memchr(h, ':', (size_t)(host_end - h));
    uint16_t port = def_port;
    if (colon != NULL) {
        long p = strtol(colon + 1, NULL, 10);
        if (p <= 0 || p > 65535) {
            return false;
        }
        port = (uint16_t)p;
        host_end = colon;
    }

    size_t hlen = (size_t)(host_end - h);
    if (hlen == 0U || hlen >= host_cap) {
        return false;
    }
    memcpy(host, h, hlen);
    host[hlen] = '\0';
    *out_port = port;

    if (slash != NULL) {
        snprintf(path, path_cap, "%s", slash);
    } else {
        snprintf(path, path_cap, "/");
    }
    return true;
}

typedef struct {
    int fd;
    bool is_tls;
    bool ssl_inited;
    bool ssl_setup_done;
    bool ca_inited;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    mbedtls_net_context net_ctx;
    mbedtls_x509_crt ca_cert;
} tiny_conn_t;

static bool tiny_is_loopback_host(const char *host)
{
    if (host == NULL || host[0] == '\0') {
        return true;
    }
    if (strcasecmp(host, "localhost") == 0 ||
        strcmp(host, "::1") == 0 || strcmp(host, "[::1]") == 0 ||
        strcmp(host, "0.0.0.0") == 0 ||
        strncmp(host, "127.", 4) == 0 ||
        strncmp(host, "169.254.", 8) == 0) {
        return true;
    }
    return false;
}

static void tiny_conn_close(tiny_conn_t *c)
{
    if (c == NULL) {
        return;
    }
    if (c->is_tls && c->ssl_inited) {
        if (c->ssl_setup_done) {
            (void)mbedtls_ssl_close_notify(&c->ssl);
        }
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        if (c->ca_inited) {
            mbedtls_x509_crt_free(&c->ca_cert);
            c->ca_inited = false;
        }
        c->ssl_inited = false;
        c->ssl_setup_done = false;
    }
    if (c->fd >= 0) {
        closesocket(c->fd);
        c->fd = -1;
    }
}

static inline bool tiny_aborted(const volatile bool *flag1, const volatile bool *flag2)
{
    return (flag1 != NULL && *flag1) || (flag2 != NULL && *flag2);
}

static bool tiny_is_loopback_ipv4(const struct sockaddr *sa)
{
    if (sa == NULL || sa->sa_family != AF_INET) {
        return false;
    }
    const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
    uint32_t ip = ntohl(sin->sin_addr.s_addr);
    uint8_t b0 = (uint8_t)((ip >> 24) & 0xFFU);
    uint8_t b1 = (uint8_t)((ip >> 16) & 0xFFU);
    /* Block 0.0.0.0/8, 127.0.0.0/8, and 169.254.0.0/16 against DNS rebinding SSRF */
    if (b0 == 0U || b0 == 127U || (b0 == 169U && b1 == 254U)) {
        return true;
    }
    return false;
}

static bk_err_t tiny_conn_open(tiny_conn_t *c, bool is_tls,
                               const char *host, uint16_t port, uint32_t timeout_ms,
                               const char *ca_pem,
                               bool allow_loopback_ip,
                               const volatile bool *abort_flag,
                               const volatile bool *abort_flag2)
{
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    c->is_tls = is_tls;

    if (tiny_aborted(abort_flag, abort_flag2)) {
        return BK_ERR_TIMEOUT;
    }

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) {
        HLOGE("DNS failed for %s", host);
        return BK_ERR_IO;
    }

    int fd = -1;
    bool blocked_ssrf_ip = false;
    for (struct addrinfo *rp = res; rp != NULL; rp = rp->ai_next) {
        if (tiny_aborted(abort_flag, abort_flag2)) {
            break;
        }
        if (!allow_loopback_ip && tiny_is_loopback_ipv4(rp->ai_addr)) {
            HLOGW("Blocked resolved loopback/link-local IP for host: %s", host);
            blocked_ssrf_ip = true;
            continue;
        }
        fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (fd < 0) {
            continue;
        }
        struct timeval tv;
        uint32_t hs_tmo_ms = (timeout_ms < 6000U) ? timeout_ms : 6000U;
        tv.tv_sec = (long)(hs_tmo_ms / 1000U);
        tv.tv_usec = (long)((hs_tmo_ms % 1000U) * 1000U);
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int rcvbuf = 64 * 1024;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (connect(fd, rp->ai_addr, rp->ai_addrlen) == 0) {
            break;
        }
        closesocket(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (tiny_aborted(abort_flag, abort_flag2)) {
        if (fd >= 0) {
            closesocket(fd);
        }
        return BK_ERR_TIMEOUT;
    }
    if (fd < 0) {
        if (blocked_ssrf_ip) {
            return BK_ERR_INVALID_ARG;
        }
        HLOGE("TCP connect failed %s:%u", host, (unsigned)port);
        return BK_ERR_IO;
    }
    c->fd = fd;

    if (!is_tls) {
        return BK_OK;
    }

    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_ctr_drbg_init(&c->drbg);
    mbedtls_entropy_init(&c->entropy);
    mbedtls_net_init(&c->net_ctx);
    c->ssl_inited = true;
    c->net_ctx.fd = fd;

    (void)mbedtls_entropy_add_source(&c->entropy, tiny_entropy_poll, NULL,
                                     16U, MBEDTLS_ENTROPY_SOURCE_STRONG);
    const char *pers = "bk_http_tiny";
    int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                   (const unsigned char *)pers, strlen(pers));
    if (rc != 0) {
        HLOGE("drbg_seed failed -0x%x", (unsigned)(-rc));
        tiny_conn_close(c);
        return BK_ERR_IO;
    }

    rc = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        HLOGE("ssl_config_defaults failed -0x%x", (unsigned)(-rc));
        tiny_conn_close(c);
        return BK_ERR_IO;
    }

    if (ca_pem != NULL && ca_pem[0] != '\0') {
        mbedtls_x509_crt_init(&c->ca_cert);
        c->ca_inited = true;
        rc = mbedtls_x509_crt_parse(&c->ca_cert,
                                    (const unsigned char *)ca_pem,
                                    strlen(ca_pem) + 1U);
        if (rc != 0) {
            HLOGE("ca_pem parse failed -0x%x", (unsigned)(-rc));
            tiny_conn_close(c);
            return BK_ERR_NET_TLS_VERIFY_FAILED;
        }
        mbedtls_ssl_conf_ca_chain(&c->conf, &c->ca_cert, NULL);
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    } else {
#if defined(CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS) && CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS
        /* shortcut: 显式启用 CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS 时允许调试降级，量产禁止开启 */
        HLOGW("INSECURE TLS: ca_pem missing for %s (CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS=y)", host);
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
#else
        HLOGE("Refusing HTTPS to %s without trusted ca_pem (fail-closed per SECURITY.md)", host);
        tiny_conn_close(c);
        return BK_ERR_NET_TLS_VERIFY_FAILED;
#endif
    }
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);

    /* Critical: setup MUST precede set_hostname so MbedTLS 3.x sends SNI! */
    rc = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (rc == 0) {
        c->ssl_setup_done = true;
        rc = mbedtls_ssl_set_hostname(&c->ssl, host);
    }
    if (rc != 0) {
        HLOGE("ssl setup/sni failed -0x%x", (unsigned)(-rc));
        tiny_conn_close(c);
        return BK_ERR_IO;
    }

    mbedtls_ssl_set_bio(&c->ssl, &c->net_ctx, mbedtls_net_send, mbedtls_net_recv, NULL);

    uint64_t deadline = bk_port_get_time_ms() + (uint64_t)timeout_ms;
    while (true) {
        if (tiny_aborted(abort_flag, abort_flag2)) {
            tiny_conn_close(c);
            return BK_ERR_TIMEOUT;
        }
        rc = mbedtls_ssl_handshake(&c->ssl);
        if (rc == 0) {
            break;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (bk_port_get_time_ms() >= deadline) {
                HLOGE("TLS handshake timeout %s", host);
                tiny_conn_close(c);
                return BK_ERR_TIMEOUT;
            }
            continue;
        }
        HLOGE("TLS handshake failed %s: -0x%x", host, (unsigned)(-rc));
        tiny_conn_close(c);
        return BK_ERR_IO;
    }

    /* Tighten per-recv socket timeout after TLS handshake completes so body reads
     * respect deadline_ms promptly while tolerating slower CDN packets. */
    {
        struct timeval tv;
        uint32_t io_tmo_ms = (timeout_ms < 3000U) ? timeout_ms : 3000U;
        tv.tv_sec = (long)(io_tmo_ms / 1000U);
        tv.tv_usec = (long)((io_tmo_ms % 1000U) * 1000U);
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    return BK_OK;
}

static int tiny_write_all(tiny_conn_t *c, const uint8_t *buf, size_t len,
                          uint64_t deadline_ms,
                          const volatile bool *abort_flag,
                          const volatile bool *abort_flag2)
{
    size_t sent = 0U;
    while (sent < len) {
        if (tiny_aborted(abort_flag, abort_flag2)) {
            return -1;
        }
        int n;
        if (c->is_tls) {
            n = mbedtls_ssl_write(&c->ssl, buf + sent, len - sent);
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (bk_port_get_time_ms() >= deadline_ms) {
                    return -1;
                }
                continue;
            }
        } else {
            n = (int)send(c->fd, buf + sent, len - sent, 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (bk_port_get_time_ms() >= deadline_ms) {
                    return -1;
                }
                continue;
            }
        }
        if (n <= 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return (int)sent;
}

static int tiny_wait_readable(tiny_conn_t *c, uint64_t deadline_ms,
                              const volatile bool *abort_flag,
                              const volatile bool *abort_flag2)
{
    if (tiny_aborted(abort_flag, abort_flag2)) {
        return -1;
    }
    if (c->is_tls && mbedtls_ssl_get_bytes_avail(&c->ssl) > 0U) {
        return 1;
    }
    if (c->fd < 0 || c->fd >= FD_SETSIZE) {
        return -1;
    }
    while (true) {
        if (tiny_aborted(abort_flag, abort_flag2)) {
            return -1;
        }
        uint64_t now = bk_port_get_time_ms();
        if (now >= deadline_ms) {
            return -1;
        }
        uint64_t rem = deadline_ms - now;
        uint32_t wait_ms = (rem < 250ULL) ? (uint32_t)rem : 250U;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(c->fd, &rfds);
        struct timeval tv;
        tv.tv_sec = (long)(wait_ms / 1000U);
        tv.tv_usec = (long)((wait_ms % 1000U) * 1000U);
        int rc = select(c->fd + 1, &rfds, NULL, NULL, &tv);
        if (rc > 0) {
            return 1;
        }
        if (rc < 0 && errno != EINTR) {
            return -1;
        }
    }
}

static int tiny_read_some(tiny_conn_t *c, uint8_t *buf, size_t len,
                          uint64_t deadline_ms,
                          const volatile bool *abort_flag,
                          const volatile bool *abort_flag2)
{
    while (true) {
        if (tiny_wait_readable(c, deadline_ms, abort_flag, abort_flag2) <= 0) {
            return -1;
        }
        int n;
        if (c->is_tls) {
            n = mbedtls_ssl_read(&c->ssl, buf, len);
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (bk_port_get_time_ms() >= deadline_ms || tiny_aborted(abort_flag, abort_flag2)) {
                    HLOGW("TLS read timeout");
                    return -1;
                }
                continue;
            }
            if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
                return 0;
            }
        } else {
            n = (int)recv(c->fd, buf, len, 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                if (bk_port_get_time_ms() >= deadline_ms || tiny_aborted(abort_flag, abort_flag2)) {
                    HLOGW("TCP read timeout");
                    return -1;
                }
                continue;
            }
        }
        return n;
    }
}

static bool get_hdr_ci(const char *hdrs, size_t hdr_len, const char *name,
                       char *out, size_t cap)
{
    size_t nlen = strlen(name);
    const char *p = hdrs;
    const char *end = hdrs + hdr_len;
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    if (nl == NULL) {
        return false;
    }
    p = nl + 1;
    while (p < end) {
        const char *le = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (le == NULL) {
            le = end;
        }
        size_t ll = (size_t)(le - p);
        if (ll > 0U && p[ll - 1U] == '\r') {
            ll--;
        }
        if (ll == 0U) {
            break;
        }
        if (ll > nlen && p[nlen] == ':' && ci_prefix(p, name)) {
            const char *v = p + nlen + 1;
            const char *ve = p + ll;
            while (v < ve && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) {
                ve--;
            }
            size_t vl = (size_t)(ve - v);
            if (vl >= cap) {
                vl = cap - 1U;
            }
            memcpy(out, v, vl);
            out[vl] = '\0';
            return true;
        }
        p = (le < end) ? (le + 1) : end;
    }
    return false;
}

static bool tiny_has_crlf(const char *s)
{
    if (s == NULL) {
        return false;
    }
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p == '\r' || *p == '\n') {
            return true;
        }
    }
    return false;
}

static bool tiny_host_eq_ci(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static size_t decode_chunked_in_place(uint8_t *buf, size_t raw_len)
{
    size_t r = 0U;
    size_t w = 0U;
    while (r < raw_len) {
        /* Parse hex chunk size line with overflow guard */
        size_t csz = 0U;
        bool has_hex = false;
        bool overflow = false;
        while (r < raw_len && buf[r] != '\r' && buf[r] != '\n' && buf[r] != ';') {
            char ch = (char)buf[r++];
            unsigned int nib = 0U;
            if (ch >= '0' && ch <= '9') {
                nib = (unsigned int)(ch - '0');
            } else if (ch >= 'a' && ch <= 'f') {
                nib = (unsigned int)(10 + ch - 'a');
            } else if (ch >= 'A' && ch <= 'F') {
                nib = (unsigned int)(10 + ch - 'A');
            } else {
                continue;
            }
            if (csz > ((SIZE_MAX - nib) >> 4)) {
                overflow = true;
            } else {
                csz = (csz << 4) | nib;
            }
            has_hex = true;
        }
        while (r < raw_len && buf[r] != '\n') {
            r++;
        }
        if (r < raw_len && buf[r] == '\n') {
            r++;
        }
        if (overflow || !has_hex || csz == 0U || r >= raw_len) {
            break;
        }
        size_t avail = raw_len - r;
        if (csz > avail) {
            csz = avail;
        }
        if (w != r) {
            memmove(buf + w, buf + r, csz);
        }
        w += csz;
        r += csz;
        if (r < raw_len && buf[r] == '\r') {
            r++;
        }
        if (r < raw_len && buf[r] == '\n') {
            r++;
        }
    }
    return w;
}

struct bk_http_tiny_conn {
    tiny_conn_t io;
    bool connected;
    bool is_tls;
    uint16_t port;
    char host[192];
    char *cur_url;
    char *path_buf;
    char *req_buf;
    char *hdr_buf;
};

static void tiny_conn_reset(bk_http_tiny_conn_t *c)
{
    if (c == NULL) {
        return;
    }
    if (c->connected) {
        tiny_conn_close(&c->io);
        c->connected = false;
    }
    c->host[0] = '\0';
    c->port = 0U;
    c->is_tls = false;
}

bk_http_tiny_conn_t *bk_http_tiny_conn_create(void)
{
    bk_http_tiny_conn_t *c =
        (bk_http_tiny_conn_t *)bk_port_malloc(sizeof(*c), BK_MEM_CAP_PSRAM, "ht_conn");
    if (c == NULL) {
        return NULL;
    }
    memset(c, 0, sizeof(*c));
    c->io.fd = -1;
    c->cur_url = (char *)bk_port_malloc(2049U, BK_MEM_CAP_PSRAM, "ht_url");
    c->path_buf = (char *)bk_port_malloc(2049U, BK_MEM_CAP_PSRAM, "ht_path");
    c->req_buf = (char *)bk_port_malloc(4096U, BK_MEM_CAP_PSRAM, "ht_req");
    c->hdr_buf = (char *)bk_port_malloc(4096U, BK_MEM_CAP_PSRAM, "ht_hdr");
    if (c->cur_url == NULL || c->path_buf == NULL || c->req_buf == NULL || c->hdr_buf == NULL) {
        bk_http_tiny_conn_destroy(c);
        return NULL;
    }
    return c;
}

void bk_http_tiny_conn_destroy(bk_http_tiny_conn_t *c)
{
    if (c == NULL) {
        return;
    }
    tiny_conn_reset(c);
    if (c->cur_url != NULL) bk_port_free(c->cur_url);
    if (c->path_buf != NULL) bk_port_free(c->path_buf);
    if (c->req_buf != NULL) bk_port_free(c->req_buf);
    if (c->hdr_buf != NULL) bk_port_free(c->hdr_buf);
    bk_port_free(c);
}

static bool str_contains_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0U) {
        return true;
    }
    for (const char *p = hay; *p != '\0'; p++) {
        size_t i = 0U;
        while (i < nlen && p[i] != '\0' &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

static bool chunked_has_end(const uint8_t *buf, size_t len)
{
    return (len >= 5U && memcmp(buf + len - 5U, "0\r\n\r\n", 5U) == 0 &&
            (len == 5U || (len >= 7U && buf[len - 7U] == '\r' && buf[len - 6U] == '\n')));
}

bk_err_t bk_http_tiny_conn_get(bk_http_tiny_conn_t *c,
                               const bk_http_tiny_req_t *req,
                               uint8_t *out_buf,
                               size_t out_cap,
                               size_t *out_len,
                               bk_http_tiny_resp_t *out_resp)
{
    if (c == NULL || req == NULL || req->url == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (out_len != NULL) {
        *out_len = 0U;
    }
    if (out_resp != NULL) {
        memset(out_resp, 0, sizeof(*out_resp));
    }

    snprintf(c->cur_url, 2049U, "%s", req->url);
    uint32_t timeout_ms = (req->timeout_ms > 0U) ? req->timeout_ms : 10000U;
    uint64_t t_start = bk_port_get_time_ms();
    uint64_t deadline_ms = t_start + (uint64_t)timeout_ms;
    bk_err_t final_err = BK_ERR_IO;
    char orig_host[192] = {0};
    bool orig_is_loopback = false;

    for (int redir = 0; redir < 5; redir++) {
        bool is_tls = false;
        char host[192] = {0};
        uint16_t port = 0U;
        if (!parse_url(c->cur_url, &is_tls, host, sizeof(host), &port, c->path_buf, 2049U)) {
            final_err = BK_ERR_INVALID_ARG;
            break;
        }
        if (redir == 0) {
            orig_is_loopback = tiny_is_loopback_host(host);
        } else if (!orig_is_loopback && tiny_is_loopback_host(host)) {
            HLOGW("Blocked SSRF redirect to loopback/link-local host: %s", host);
            final_err = BK_ERR_INVALID_ARG;
            break;
        }

        char host_hdr[208];
        if ((is_tls && port != 443U) || (!is_tls && port != 80U)) {
            snprintf(host_hdr, sizeof(host_hdr), "%s:%u", host, (unsigned)port);
        } else {
            snprintf(host_hdr, sizeof(host_hdr), "%s", host);
        }

        if (tiny_has_crlf(c->path_buf) || tiny_has_crlf(host) ||
            tiny_has_crlf(req->user_agent) || tiny_has_crlf(req->referer) ||
            tiny_has_crlf(req->cookie)) {
            final_err = BK_ERR_INVALID_ARG;
            break;
        }
        if (orig_host[0] == '\0') {
            snprintf(orig_host, sizeof(orig_host), "%s", host);
        }
        bool same_origin_cookie = tiny_host_eq_ci(host, orig_host);

        size_t pos = 0U;
        const size_t req_cap = 4096U;
        bool req_overflow = false;
        int n = snprintf(c->req_buf, req_cap,
                         "GET %s HTTP/1.1\r\n"
                         "Host: %s\r\n"
                         "User-Agent: %s\r\n"
                         "Accept: */*\r\n"
                         "Accept-Language: zh-CN,zh;q=0.9\r\n"
                         "Accept-Encoding: identity\r\n"
                         "Connection: keep-alive\r\n",
                         c->path_buf, host_hdr,
                         (req->user_agent && req->user_agent[0]) ? req->user_agent : "Mozilla/5.0");
        if (n < 0 || (size_t)n >= req_cap) {
            req_overflow = true;
        } else {
            pos = (size_t)n;
        }
        if (!req_overflow && req->referer != NULL && req->referer[0] != '\0') {
            n = snprintf(c->req_buf + pos, req_cap - pos, "Referer: %s\r\n", req->referer);
            if (n < 0 || (size_t)n >= req_cap - pos) {
                req_overflow = true;
            } else {
                pos += (size_t)n;
            }
        }
        if (!req_overflow && same_origin_cookie && req->cookie != NULL && req->cookie[0] != '\0') {
            n = snprintf(c->req_buf + pos, req_cap - pos, "Cookie: %s\r\n", req->cookie);
            if (n < 0 || (size_t)n >= req_cap - pos) {
                req_overflow = true;
            } else {
                pos += (size_t)n;
            }
        }
        if (!req_overflow && req->use_range) {
            n = snprintf(c->req_buf + pos, req_cap - pos, "Range: bytes=%llu-%llu\r\n",
                         (unsigned long long)req->range_start,
                         (unsigned long long)req->range_end);
            if (n < 0 || (size_t)n >= req_cap - pos) {
                req_overflow = true;
            } else {
                pos += (size_t)n;
            }
        }
        if (req_overflow || pos + 3U > req_cap) {
            final_err = BK_ERR_PAYLOAD_TOO_LARGE;
            break;
        }
        c->req_buf[pos++] = '\r';
        c->req_buf[pos++] = '\n';
        c->req_buf[pos] = '\0';

        /* Try reused keep-alive socket first; on stale-socket EOF, reconnect once cleanly */
        size_t htot = 0U;
        char *sep = NULL;
        bool io_ok = false;
        bool used_reused = false;
        for (int attempt = 0; attempt < 2; attempt++) {
            if (tiny_aborted(req->abort_flag, req->abort_flag2)) {
                tiny_conn_reset(c);
                final_err = BK_ERR_TIMEOUT;
                io_ok = false;
                break;
            }
            bool reused = (c->connected && c->is_tls == is_tls &&
                           c->port == port && strcmp(c->host, host) == 0);
            used_reused = reused;
            if (!reused) {
                tiny_conn_reset(c);
                bk_err_t cerr = tiny_conn_open(&c->io, is_tls, host, port, timeout_ms,
                                               req->ca_pem, orig_is_loopback,
                                               req->abort_flag, req->abort_flag2);
                if (cerr != BK_OK) {
                    final_err = cerr;
                    io_ok = false;
                    break;
                }
                c->connected = true;
                c->is_tls = is_tls;
                c->port = port;
                snprintf(c->host, sizeof(c->host), "%s", host);
                deadline_ms = bk_port_get_time_ms() + (uint64_t)timeout_ms;
            }

            if (tiny_write_all(&c->io, (const uint8_t *)c->req_buf, pos,
                               deadline_ms, req->abort_flag, req->abort_flag2) < 0) {
                tiny_conn_reset(c);
                if (reused && !tiny_aborted(req->abort_flag, req->abort_flag2)) {
                    continue;
                }
                final_err = tiny_aborted(req->abort_flag, req->abort_flag2) ? BK_ERR_TIMEOUT : BK_ERR_IO;
                io_ok = false;
                break;
            }

            htot = 0U;
            sep = NULL;
            while (htot + 1U < 4096U) {
                int nr = tiny_read_some(&c->io, (uint8_t *)c->hdr_buf + htot, 4095U - htot,
                                        deadline_ms, req->abort_flag, req->abort_flag2);
                if (nr <= 0) {
                    break;
                }
                htot += (size_t)nr;
                c->hdr_buf[htot] = '\0';
                sep = strstr(c->hdr_buf, "\r\n\r\n");
                if (sep != NULL) {
                    break;
                }
            }

            if (sep == NULL) {
                tiny_conn_reset(c);
                if (reused && htot == 0U && !tiny_aborted(req->abort_flag, req->abort_flag2)) {
                    continue;
                }
                final_err = tiny_aborted(req->abort_flag, req->abort_flag2) ? BK_ERR_TIMEOUT : BK_ERR_IO;
                io_ok = false;
                break;
            }

            io_ok = true;
            break;
        }

        if (!io_ok || sep == NULL) {
            break;
        }

        size_t hdr_len = (size_t)(sep - c->hdr_buf) + 4U;
        int status = 0;
        (void)sscanf(c->hdr_buf, "HTTP/%*d.%*d %d", &status);

        char conn_hdr[64] = {0};
        bool srv_close = get_hdr_ci(c->hdr_buf, hdr_len, "Connection", conn_hdr, sizeof(conn_hdr)) &&
                         str_contains_ci(conn_hdr, "close");

        bool has_clen = false;
        uint64_t clen = 0U;
        char cl_str[32] = {0};
        if (get_hdr_ci(c->hdr_buf, hdr_len, "Content-Length", cl_str, sizeof(cl_str))) {
            has_clen = true;
            clen = (uint64_t)strtoull(cl_str, NULL, 10);
        }

        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            /* Reuse heap-allocated c->path_buf instead of a 2049-byte stack buffer */
            c->path_buf[0] = '\0';
            bool has_loc = get_hdr_ci(c->hdr_buf, hdr_len, "Location", c->path_buf, 2049U) &&
                           c->path_buf[0] != '\0';
            tiny_conn_reset(c);
            if (has_loc) {
                if (ci_prefix(c->path_buf, "http://")) {
                    if (is_tls) {
                        /* Never downgrade an HTTPS request to plaintext HTTP on redirect. */
                        HLOGW("Refusing HTTPS -> HTTP redirect downgrade: %s", c->path_buf);
                        final_err = BK_ERR_NOT_SUPPORTED;
                        break;
                    }
                    snprintf(c->cur_url, 2049U, "%s", c->path_buf);
                } else if (ci_prefix(c->path_buf, "https://")) {
                    snprintf(c->cur_url, 2049U, "%s", c->path_buf);
                } else if (c->path_buf[0] == '/' && c->path_buf[1] == '/') {
                    snprintf(c->cur_url, 2049U, "%s:%s", is_tls ? "https" : "http", c->path_buf);
                } else if (c->path_buf[0] == '/') {
                    snprintf(c->cur_url, 2049U, "%s://%s%s",
                             is_tls ? "https" : "http", host_hdr, c->path_buf);
                } else {
                    snprintf(c->cur_url, 2049U, "%s://%s/%s",
                             is_tls ? "https" : "http", host_hdr, c->path_buf);
                }
                continue;
            }
            final_err = BK_ERR_IO;
            break;
        }

        uint64_t total_sz = clen;
        char cr_str[96] = {0};
        if (get_hdr_ci(c->hdr_buf, hdr_len, "Content-Range", cr_str, sizeof(cr_str))) {
            const char *slash = strchr(cr_str, '/');
            if (slash != NULL && slash[1] != '\0' && slash[1] != '*') {
                uint64_t t = (uint64_t)strtoull(slash + 1, NULL, 10);
                if (t > 0U) {
                    total_sz = t;
                }
            }
        }

        char te_str[64] = {0};
        bool is_chunked = get_hdr_ci(c->hdr_buf, hdr_len, "Transfer-Encoding", te_str, sizeof(te_str)) &&
                          str_contains_ci(te_str, "chunked");

        if (out_resp != NULL) {
            out_resp->status_code = status;
            out_resp->content_length = clen;
            out_resp->total_size = total_sz;
            snprintf(out_resp->final_url, sizeof(out_resp->final_url), "%s", c->cur_url);
        }

        /* Read body while tracking exact framing so keep-alive stays 100% aligned */
        size_t got = 0U;
        bool can_keep = !srv_close;
        bool body_truncated = false;
        size_t extra = htot - hdr_len;

        if (out_buf != NULL && out_cap > 0U) {
            if (extra > 0U) {
                size_t copy = extra;
                if (!is_chunked && has_clen && (uint64_t)copy > clen) {
                    copy = (size_t)clen;
                    can_keep = false;
                }
                if (copy > out_cap) {
                    copy = out_cap;
                    can_keep = false;
                }
                memcpy(out_buf, c->hdr_buf + hdr_len, copy);
                got += copy;
            }

            if (!is_chunked && has_clen) {
                uint64_t body_read = (uint64_t)extra;
                if (body_read > clen) {
                    body_read = clen;
                }
                while (body_read < clen) {
                    if (got < out_cap) {
                        size_t want = (size_t)(clen - body_read);
                        if (want > out_cap - got) {
                            want = out_cap - got;
                        }
                        int nr = tiny_read_some(&c->io, out_buf + got, want,
                                                deadline_ms, req->abort_flag, req->abort_flag2);
                        if (nr <= 0) {
                            can_keep = false;
                            body_truncated = true;
                            break;
                        }
                        got += (size_t)nr;
                        body_read += (uint64_t)nr;
                    } else {
                        /* Caller buffer full: drain small remainder (<= 4 KB) or drop connection */
                        uint64_t rem = clen - body_read;
                        if (rem > 4096U) {
                            can_keep = false;
                            break;
                        }
                        uint8_t trash[256];
                        size_t want = (rem < sizeof(trash)) ? (size_t)rem : sizeof(trash);
                        int nr = tiny_read_some(&c->io, trash, want,
                                                deadline_ms, req->abort_flag, req->abort_flag2);
                        if (nr <= 0) {
                            can_keep = false;
                            break;
                        }
                        body_read += (uint64_t)nr;
                    }
                }
                if (body_read != clen) {
                    can_keep = false;
                }
            } else if (is_chunked) {
                while (got < out_cap && !chunked_has_end(out_buf, got)) {
                    int nr = tiny_read_some(&c->io, out_buf + got, out_cap - got,
                                            deadline_ms, req->abort_flag, req->abort_flag2);
                    if (nr <= 0) {
                        can_keep = false;
                        body_truncated = true;
                        break;
                    }
                    got += (size_t)nr;
                }
                if (!chunked_has_end(out_buf, got)) {
                    can_keep = false;
                }
                if (got > 0U) {
                    got = decode_chunked_in_place(out_buf, got);
                }
            } else if (status != 204 && status != 304) {
                can_keep = false;
                while (got < out_cap) {
                    int nr = tiny_read_some(&c->io, out_buf + got, out_cap - got,
                                            deadline_ms, req->abort_flag, req->abort_flag2);
                    if (nr <= 0) {
                        break;
                    }
                    got += (size_t)nr;
                }
            }
        } else {
            /* No body requested: keep alive only if response truly has zero body */
            if (!has_clen || clen > 0U || is_chunked) {
                can_keep = false;
            }
        }

        if (!can_keep) {
            tiny_conn_reset(c);
        }
        if (tiny_aborted(req->abort_flag, req->abort_flag2)) {
            final_err = BK_ERR_TIMEOUT;
            break;
        }
        if (body_truncated) {
            HLOGW("Body truncated st=%d got=%u/%llu", status, (unsigned)got,
                  (unsigned long long)clen);
            final_err = (bk_port_get_time_ms() >= deadline_ms) ? BK_ERR_TIMEOUT : BK_ERR_IO;
            break;
        }
        if (out_len != NULL) {
            *out_len = got;
        }
        uint32_t dt = (uint32_t)(bk_port_get_time_ms() - t_start);
        if (req->use_range || dt > 1500U) {
            HLOGI("GET %s st=%d got=%u/%llu dt=%ums reused=%d keep=%d",
                  req->use_range ? "range" : host, status, (unsigned)got,
                  (unsigned long long)clen, (unsigned)dt,
                  used_reused ? 1 : 0, can_keep ? 1 : 0);
        }
        final_err = BK_OK;
        break;
    }

    return final_err;
}

bk_err_t bk_http_tiny_get(const bk_http_tiny_req_t *req,
                          uint8_t *out_buf,
                          size_t out_cap,
                          size_t *out_len,
                          bk_http_tiny_resp_t *out_resp)
{
    bk_http_tiny_conn_t *c = bk_http_tiny_conn_create();
    if (c == NULL) {
        return BK_ERR_NO_MEM;
    }
    bk_err_t err = bk_http_tiny_conn_get(c, req, out_buf, out_cap, out_len, out_resp);
    bk_http_tiny_conn_destroy(c);
    return err;
}

#endif /* BK_OF_BUILDING_TARGET_ARMINO || BK_OF_TARGET_ARMINO */
