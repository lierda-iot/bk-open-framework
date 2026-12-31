/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_video_push.h"

#include <stdio.h>

int main(void)
{
    bk_push_server_config_t cfg = {
        .device_name = "BK-Robot",
        .device_ip = "192.168.1.88",
        .version = "0.1.0",
        .token = "Demo2345",
        .port = 0U,
        .bind_ephemeral_port = true,
    };

    bk_push_server_handle_t srv = NULL;
    if (bk_push_server_create(&cfg, &srv) != BK_OK ||
        bk_push_server_start(srv) != BK_OK) {
        fprintf(stderr, "FAIL: start bk_video_push\n");
        return 1;
    }

    char qr_url[128] = {0};
    if (bk_push_server_format_qr_url(srv, qr_url, sizeof(qr_url)) != BK_OK) {
        fprintf(stderr, "FAIL: format qr url\n");
        bk_push_server_destroy(srv);
        return 1;
    }

    char extracted[BK_PUSH_URL_MAX_LEN + 1U] = {0};
    const char *sample =
        "【示例视频】 https://nas.example.local/videos/demo.mp4?token=abc123。快来投屏";
    if (bk_push_extract_url(sample, extracted, sizeof(extracted)) != BK_OK ||
        bk_push_validate_url(extracted, "192.168.1.88") != BK_OK) {
        fprintf(stderr, "FAIL: extract/validate sample url\n");
        bk_push_server_destroy(srv);
        return 1;
    }

    printf("PASS: example_video_push qr=%s extracted=%s\n", qr_url, extracted);
    bk_push_server_destroy(srv);
    return 0;
}
