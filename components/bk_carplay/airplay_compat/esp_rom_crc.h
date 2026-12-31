/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#define esp_rom_crc32_le cp_esp_rom_crc32_le
uint32_t cp_esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len);
