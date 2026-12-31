/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#define esp_fill_random cp_esp_fill_random
void cp_esp_fill_random(void *buf, size_t len);
