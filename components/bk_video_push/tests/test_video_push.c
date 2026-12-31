/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_video_push.h"
#include "bk_port_os.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int send_http_raw(uint16_t port, const char *req, size_t req_len,
                         size_t chunk_size, char *resp, size_t resp_cap)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    assert(rc == 0);

    size_t sent = 0U;
    while (sent < req_len) {
        size_t n = req_len - sent;
        if (chunk_size > 0U && n > chunk_size) {
            n = chunk_size;
        }
        ssize_t w = send(fd, req + sent, n, 0);
        assert(w > 0);
        sent += (size_t)w;
        if (chunk_size > 0U && sent < req_len) {
            bk_port_sleep_ms(2U);
        }
    }

    size_t total = 0U;
    while (total + 1U < resp_cap) {
        ssize_t r = recv(fd, resp + total, resp_cap - 1U - total, 0);
        if (r <= 0) {
            break;
        }
        total += (size_t)r;
    }
    resp[total] = '\0';
    close(fd);

    int status = 0;
    if (sscanf(resp, "HTTP/1.1 %d", &status) != 1) {
        return -1;
    }
    return status;
}

static void test_url_helpers(void)
{
    char url[BK_PUSH_URL_MAX_LEN + 1U];

    /* Share text with Chinese title and punctuation around a direct MP4 URL */
    const char *share =
        "【示例视频】 https://nas.example.local/videos/demo.mp4?token=abc123。快来投屏";
    assert(bk_push_extract_url(share, url, sizeof(url)) == BK_OK);
    assert(strcmp(url, "https://nas.example.local/videos/demo.mp4?token=abc123") == 0);
    assert(bk_push_validate_url(url, "192.168.1.50") == BK_OK);

    /* Direct LAN NAS MP4 link with query */
    assert(bk_push_validate_url("http://192.168.1.10:8096/movies/demo.MP4?token=1", "192.168.1.50") == BK_OK);

    /* Reject non-MP4 URLs, non-http schemes, loopback, and self IP */
    assert(bk_push_validate_url("https://www.youtube.com/watch?v=dQw4w9WgXcQ", "192.168.1.50") == BK_ERR_NOT_SUPPORTED);
    assert(bk_push_validate_url("file:///etc/passwd.mp4", "192.168.1.50") == BK_ERR_INVALID_ARG);
    assert(bk_push_validate_url("http://127.0.0.1/a.mp4", "192.168.1.50") == BK_ERR_NOT_SUPPORTED);
    assert(bk_push_validate_url("http://192.168.1.50:8080/a.mp4", "192.168.1.50") == BK_ERR_NOT_SUPPORTED);

    /* No URL in text */
    assert(bk_push_extract_url("这里没有网址", url, sizeof(url)) == BK_ERR_NOT_FOUND);

    /* Portal HTML budget check (<= 8 KB) */
    assert(bk_push_portal_html_size() > 512U);
    assert(bk_push_portal_html_size() <= 8192U);
}

typedef struct {
    bk_push_server_handle_t srv;
    int calls;
    bk_push_cmd_type_t last_type;
    bk_push_ctl_act_t last_act;
    bk_err_t reentrant_status_rc;
} urgent_cb_ctx_t;

static void on_urgent_test_cb(bk_push_cmd_type_t type, bk_push_ctl_act_t act, void *user_ctx)
{
    urgent_cb_ctx_t *ctx = (urgent_cb_ctx_t *)user_ctx;
    ctx->calls++;
    ctx->last_type = type;
    ctx->last_act = act;
    /* Must NOT self-deadlock when calling back into server APIs from urgent callback */
    bk_push_status_t st;
    ctx->reentrant_status_rc = bk_push_server_get_status(ctx->srv, &st);
}

static void test_http_end_to_end(void)
{
    urgent_cb_ctx_t uctx;
    memset(&uctx, 0, sizeof(uctx));
    bk_push_server_config_t cfg = {
        .device_name = "BK-Robot-Test",
        .device_ip = "192.168.1.50",
        .version = "0.1.0",
        .token = "AbCd2345",
        .port = 0U,
        .bind_ephemeral_port = true,
        .on_urgent_cmd = on_urgent_test_cb,
        .user_ctx = &uctx,
    };

    bk_push_server_handle_t srv = NULL;
    assert(bk_push_server_create(&cfg, &srv) == BK_OK);
    uctx.srv = srv;
    assert(bk_push_server_start(srv) == BK_OK);
    uint16_t port = bk_push_server_get_port(srv);
    assert(port > 0U);

    char qr_url[128] = {0};
    assert(bk_push_server_format_qr_url(srv, qr_url, sizeof(qr_url)) == BK_OK);
    assert(strstr(qr_url, "http://192.168.1.50:") != NULL);
    assert(strstr(qr_url, "/?t=AbCd2345") != NULL);

    char resp[12288];
    char req[4096];

    /* 1. GET /?t=AbCd2345 returns portal HTML */
    int len = snprintf(req, sizeof(req),
                       "GET /?t=AbCd2345 HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n\r\n",
                       (unsigned)port);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 200);
    assert(strstr(resp, "<!DOCTYPE html>") != NULL);
    assert(strstr(resp, "/api/play") != NULL);

    /* 2. Wrong token returns 401 */
    len = snprintf(req, sizeof(req),
                   "GET /api/info HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nX-Token: WRONG123\r\n\r\n",
                   (unsigned)port);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 401);

    /* 3. Cross-origin POST returns 403 */
    const char *body_mp4 = "{\"text\":\"【示例视频】 https://nas.example.local/videos/demo.mp4?token=abc123\"}";
    len = snprintf(req, sizeof(req),
                   "POST /api/play HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "Origin: http://evil.example\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)strlen(body_mp4), body_mp4);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 403);

    /* 4. Valid GET /api/info */
    len = snprintf(req, sizeof(req),
                   "GET /api/info HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nX-Token: AbCd2345\r\n\r\n",
                   (unsigned)port);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 200);
    assert(strstr(resp, "\"name\":\"BK-Robot-Test\"") != NULL);

    /* 5. CTL in READY state returns 409 */
    const char *body_pause = "{\"act\":\"pause\",\"v\":0}";
    len = snprintf(req, sizeof(req),
                   "POST /api/ctl HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)strlen(body_pause), body_pause);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 409);

    /* 6. Valid POST /api/play with MP4 direct URL share text */
    len = snprintf(req, sizeof(req),
                   "POST /api/play HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "Origin: http://127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json; charset=utf-8\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)port, (unsigned)strlen(body_mp4), body_mp4);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 202);
    assert(strstr(resp, "\"session\":1") != NULL);

    bk_push_cmd_t cmd;
    assert(bk_push_server_poll_cmd(srv, &cmd) == BK_OK);
    assert(cmd.type == BK_PUSH_CMD_PLAY);
    assert(cmd.session == 1U);
    assert(strcmp(cmd.url, "https://nas.example.local/videos/demo.mp4?token=abc123") == 0);

    /* 7. Immediate second play hits 1/sec rate limit (429 BUSY) */
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 429);
    assert(strstr(resp, "\"err\":\"BUSY\"") != NULL);

    /* 8. Status & CTL during playback */
    bk_push_status_t st = {
        .session = 1U,
        .state = BK_PUSH_STATE_PLAYING,
        .pos_ms = 15000U,
        .dur_ms = 362000U,
        .buf_pct = 100U,
    };
    snprintf(st.title, sizeof(st.title), "Demo Video");
    assert(bk_push_server_set_status(srv, &st) == BK_OK);

    len = snprintf(req, sizeof(req),
                   "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nX-Token: AbCd2345\r\n\r\n",
                   (unsigned)port);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 200);
    assert(strstr(resp, "\"state\":\"PLAYING\"") != NULL);
    assert(strstr(resp, "\"pos_ms\":15000") != NULL);

    len = snprintf(req, sizeof(req),
                   "POST /api/ctl HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)strlen(body_pause), body_pause);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 200);
    assert(bk_push_server_poll_cmd(srv, &cmd) == BK_OK);
    assert(cmd.type == BK_PUSH_CMD_CTL && cmd.ctl_act == BK_PUSH_CTL_PAUSE);

    /* 8b. STOP triggers on_urgent_cmd outside srv->lock (re-entrant API call must not deadlock) */
    const char *body_stop = "{\"act\":\"stop\",\"v\":0}";
    len = snprintf(req, sizeof(req),
                   "POST /api/ctl HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)strlen(body_stop), body_stop);
    int calls_before_stop = uctx.calls;
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 200);
    assert(uctx.calls == calls_before_stop + 1);
    assert(uctx.last_type == BK_PUSH_CMD_CTL && uctx.last_act == BK_PUSH_CTL_STOP);
    assert(uctx.reentrant_status_rc == BK_OK);
    assert(bk_push_server_poll_cmd(srv, &cmd) == BK_OK);
    assert(cmd.type == BK_PUSH_CMD_CTL && cmd.ctl_act == BK_PUSH_CTL_STOP);

    /* 9. Wait >1s then test 2 KB URL sent in fragmented 128-byte TCP chunks */
    bk_port_sleep_ms(1050U);
    char long_url[2040];
    const char *prefix = "https://cdn.example.com/videos/demo.mp4?sig=";
    size_t plen = strlen(prefix);
    memcpy(long_url, prefix, plen);
    for (size_t i = plen; i < 2000U; i++) {
        long_url[i] = (char)('a' + (i % 26U));
    }
    long_url[2000U] = '\0';

    char long_body[2200];
    int blen = snprintf(long_body, sizeof(long_body), "{\"text\":\"%s\"}", long_url);
    assert(blen > 2000);
    len = snprintf(req, sizeof(req),
                   "POST /api/play HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %d\r\n\r\n%s",
                   (unsigned)port, blen, long_body);
    assert(send_http_raw(port, req, (size_t)len, 128U, resp, sizeof(resp)) == 202);
    assert(bk_push_server_poll_cmd(srv, &cmd) == BK_OK);
    assert(cmd.type == BK_PUSH_CMD_PLAY);
    assert(cmd.session == 2U);
    assert(strcmp(cmd.url, long_url) == 0);

    /* 10. Unsupported site returns 415 */
    bk_port_sleep_ms(1050U);
    const char *body_yt = "{\"text\":\"https://www.youtube.com/watch?v=abc\"}";
    len = snprintf(req, sizeof(req),
                   "POST /api/play HTTP/1.1\r\n"
                   "Host: 127.0.0.1:%u\r\n"
                   "X-Token: AbCd2345\r\n"
                   "Content-Type: application/json\r\n"
                   "Content-Length: %u\r\n\r\n%s",
                   (unsigned)port, (unsigned)strlen(body_yt), body_yt);
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 415);
    assert(strstr(resp, "\"err\":\"UNSUPPORTED_SITE\"") != NULL);

    /* 11. 5 consecutive auth failures trigger 30s cooldown (429) */
    len = snprintf(req, sizeof(req),
                   "GET /api/info HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nX-Token: BADTOKEN\r\n\r\n",
                   (unsigned)port);
    for (int i = 0; i < 4; i++) {
        assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 401);
    }
    assert(send_http_raw(port, req, (size_t)len, 0U, resp, sizeof(resp)) == 429);

    /* Reset token clears cooldown */
    char new_tok[BK_PUSH_TOKEN_LEN + 1U] = {0};
    assert(bk_push_server_reset_token(srv, new_tok, sizeof(new_tok)) == BK_OK);
    assert(strlen(new_tok) == BK_PUSH_TOKEN_LEN);

    bk_push_server_destroy(srv);
}

int main(void)
{
    test_url_helpers();
    test_http_end_to_end();
    printf("PASS: test_push_server (html=%u bytes)\n", (unsigned)bk_push_portal_html_size());
    return 0;
}
