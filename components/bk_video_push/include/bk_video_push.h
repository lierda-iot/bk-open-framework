/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_VIDEO_PUSH_H
#define BK_OPEN_FRAMEWORK_BK_VIDEO_PUSH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_PUSH_URL_MAX_LEN          2048U
#define BK_PUSH_REQ_MAX_BYTES        3072U
#define BK_PUSH_TOKEN_LEN            8U
#define BK_PUSH_DEVICE_NAME_MAX_LEN  32U
#define BK_PUSH_TITLE_MAX_LEN        128U
#define BK_PUSH_ERR_CODE_MAX_LEN     32U
#define BK_PUSH_DEFAULT_PORT         8080U
#define BK_PUSH_CMD_QUEUE_CAP        8U

typedef enum {
    BK_PUSH_STATE_NO_WIFI = 0,
    BK_PUSH_STATE_CONNECTING,
    BK_PUSH_STATE_READY,
    BK_PUSH_STATE_RESOLVING,
    BK_PUSH_STATE_BUFFERING,
    BK_PUSH_STATE_PLAYING,
    BK_PUSH_STATE_REBUFFER,
    BK_PUSH_STATE_ERROR,
} bk_push_state_t;

typedef enum {
    BK_PUSH_CMD_NONE = 0,
    BK_PUSH_CMD_PLAY,
    BK_PUSH_CMD_CTL,
} bk_push_cmd_type_t;

typedef enum {
    BK_PUSH_CTL_PAUSE = 1,
    BK_PUSH_CTL_RESUME,
    BK_PUSH_CTL_SEEK,
    BK_PUSH_CTL_VOL,
    BK_PUSH_CTL_STOP,
} bk_push_ctl_act_t;

typedef struct {
    bk_push_cmd_type_t type;
    uint32_t session;
    char url[BK_PUSH_URL_MAX_LEN + 1U];
    bk_push_ctl_act_t ctl_act;
    int32_t ctl_value;
} bk_push_cmd_t;

typedef struct {
    uint32_t session;
    bk_push_state_t state;
    char title[BK_PUSH_TITLE_MAX_LEN + 1U];
    uint32_t pos_ms;
    uint32_t dur_ms;
    uint8_t buf_pct;
    char err[BK_PUSH_ERR_CODE_MAX_LEN + 1U];
} bk_push_status_t;

typedef void (*bk_push_urgent_cmd_cb_t)(bk_push_cmd_type_t type,
                                        bk_push_ctl_act_t act,
                                        void *user_ctx);

typedef struct {
    const char *device_name; /* Defaults to "BK7259" */
    const char *device_ip;   /* Optional IPv4 string used for QR formatting & anti-loopback check */
    const char *version;     /* Defaults to "0.1.0" */
    const char *token;       /* Optional 8-char pairing token; NULL/empty auto-generates random token */
    uint16_t port;           /* 0 uses BK_PUSH_DEFAULT_PORT (8080); on host use 0 with ephemeral flag or explicit port */
    bool bind_ephemeral_port;/* If true and port == 0, bind OS-assigned port (useful for host tests) */
    bk_push_urgent_cmd_cb_t on_urgent_cmd; /* Optional hook invoked before enqueueing PLAY/STOP to abort blocking I/O */
    void *user_ctx;
} bk_push_server_config_t;

#ifdef __cplusplus
#define BK_VIDEO_PUSH_CONFIG_DEFAULT() \
    { "BK7259", NULL, "0.1.0", NULL, BK_PUSH_DEFAULT_PORT, false, NULL, NULL }
#else
#define BK_VIDEO_PUSH_CONFIG_DEFAULT() \
    { .device_name = "BK7259", .device_ip = NULL, .version = "0.1.0", .token = NULL, \
      .port = BK_PUSH_DEFAULT_PORT, .bind_ephemeral_port = false, \
      .on_urgent_cmd = NULL, .user_ctx = NULL }
#endif

typedef struct bk_push_server *bk_push_server_handle_t;

bk_err_t bk_push_server_create(const bk_push_server_config_t *cfg,
                               bk_push_server_handle_t *out_server);
void bk_push_server_destroy(bk_push_server_handle_t server);

bk_err_t bk_push_server_start(bk_push_server_handle_t server);
void bk_push_server_stop(bk_push_server_handle_t server);
bool bk_push_server_is_running(bk_push_server_handle_t server);

uint16_t bk_push_server_get_port(bk_push_server_handle_t server);
bk_err_t bk_push_server_get_token(bk_push_server_handle_t server, char *out_token, size_t cap);
bk_err_t bk_push_server_reset_token(bk_push_server_handle_t server, char *out_token, size_t cap);
bk_err_t bk_push_server_set_device_ip(bk_push_server_handle_t server, const char *ip_str);
bk_err_t bk_push_server_format_qr_url(bk_push_server_handle_t server, char *out_url, size_t cap);

bk_err_t bk_push_server_set_status(bk_push_server_handle_t server, const bk_push_status_t *status);
bk_err_t bk_push_server_get_status(bk_push_server_handle_t server, bk_push_status_t *out_status);

/* Non-blocking pop from internal command queue. Returns BK_ERR_NOT_FOUND when empty. */
bk_err_t bk_push_server_poll_cmd(bk_push_server_handle_t server, bk_push_cmd_t *out_cmd);

/* Pure helpers exposed for unit testing and reuse */
const char *bk_push_state_to_str(bk_push_state_t state);
const char *bk_push_ctl_act_to_str(bk_push_ctl_act_t act);
bk_err_t bk_push_extract_url(const char *text, char *out_url, size_t out_cap);
bk_err_t bk_push_validate_url(const char *url, const char *device_ip);
size_t bk_push_portal_html_size(void);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_VIDEO_PUSH_H */
