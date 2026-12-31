/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "esp_err.h"
#define esp_efuse_mac_get_default cp_esp_efuse_mac_get_default
esp_err_t cp_esp_efuse_mac_get_default(uint8_t mac[6]);
