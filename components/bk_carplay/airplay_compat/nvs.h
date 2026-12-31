/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
typedef uint32_t cp_nvs_handle_t;
#define nvs_handle_t cp_nvs_handle_t
typedef enum { NVS_READONLY = 0, NVS_READWRITE = 1 } cp_nvs_open_mode_t;
#define nvs_open_mode_t cp_nvs_open_mode_t
#define nvs_flash_init cp_nvs_flash_init
#define nvs_open       cp_nvs_open
#define nvs_close      cp_nvs_close
#define nvs_commit     cp_nvs_commit
#define nvs_get_blob   cp_nvs_get_blob
#define nvs_set_blob   cp_nvs_set_blob
#define nvs_get_u8     cp_nvs_get_u8
#define nvs_set_u8     cp_nvs_set_u8
#define nvs_get_u16    cp_nvs_get_u16
#define nvs_set_u16    cp_nvs_set_u16
esp_err_t cp_nvs_flash_init(void);
esp_err_t cp_nvs_open(const char *ns, cp_nvs_open_mode_t mode, cp_nvs_handle_t *out);
void cp_nvs_close(cp_nvs_handle_t h);
esp_err_t cp_nvs_commit(cp_nvs_handle_t h);
esp_err_t cp_nvs_get_blob(cp_nvs_handle_t h, const char *key, void *out, size_t *len);
esp_err_t cp_nvs_set_blob(cp_nvs_handle_t h, const char *key, const void *val, size_t len);
esp_err_t cp_nvs_get_u8(cp_nvs_handle_t h, const char *key, uint8_t *out);
esp_err_t cp_nvs_set_u8(cp_nvs_handle_t h, const char *key, uint8_t val);
esp_err_t cp_nvs_get_u16(cp_nvs_handle_t h, const char *key, uint16_t *out);
esp_err_t cp_nvs_set_u16(cp_nvs_handle_t h, const char *key, uint16_t val);
