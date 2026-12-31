/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_HTTP_TINY_H
#define BK_HTTP_TINY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *url;
    const char *referer;
    const char *user_agent;
    const char *cookie;
    const char *ca_pem; /* Trusted PEM CA bundle; required for https:// unless CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS=y */
    bool use_range;
    uint64_t range_start;
    uint64_t range_end; /* inclusive */
    uint32_t timeout_ms;
    const volatile bool *abort_flag;
    const volatile bool *abort_flag2;
} bk_http_tiny_req_t;

typedef struct {
    int status_code;
    uint64_t content_length;
    uint64_t total_size; /* parsed from Content-Range if 206, else content_length */
    char final_url[2049];
} bk_http_tiny_resp_t;

typedef struct bk_http_tiny_conn bk_http_tiny_conn_t;

bk_http_tiny_conn_t *bk_http_tiny_conn_create(void);
void bk_http_tiny_conn_destroy(bk_http_tiny_conn_t *conn);

bk_err_t bk_http_tiny_conn_get(bk_http_tiny_conn_t *conn,
                               const bk_http_tiny_req_t *req,
                               uint8_t *out_buf,
                               size_t out_cap,
                               size_t *out_len,
                               bk_http_tiny_resp_t *out_resp);

bk_err_t bk_http_tiny_get(const bk_http_tiny_req_t *req,
                          uint8_t *out_buf,
                          size_t out_cap,
                          size_t *out_len,
                          bk_http_tiny_resp_t *out_resp);

#ifdef __cplusplus
}
#endif

#endif /* BK_HTTP_TINY_H */
