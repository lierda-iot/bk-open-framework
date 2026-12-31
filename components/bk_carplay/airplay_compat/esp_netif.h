/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "esp_err.h"
typedef struct netif esp_netif_t;
typedef struct { uint32_t addr[4]; uint8_t zone; } esp_ip6_addr_t;
