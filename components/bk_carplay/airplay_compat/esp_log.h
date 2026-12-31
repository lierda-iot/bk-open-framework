/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <components/log.h>
#define ESP_LOGE(tag, fmt, ...) BK_LOGE((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) BK_LOGW((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) BK_LOGI((char *)(tag), fmt "\r\n", ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) do { (void)(tag); } while (0)
