/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <FreeRTOS.h>
#include "freertos/task.h"
#ifndef pdMS_TO_TICKS
#define pdMS_TO_TICKS(xTimeInMs) ((TickType_t)(((uint64_t)(xTimeInMs) * (uint64_t)configTICK_RATE_HZ) / 1000ULL))
#endif
#ifndef xTaskCreatePinnedToCore
#define xTaskCreatePinnedToCore(pvTaskCode, pcName, usStackDepth, pvParameters, uxPriority, pxCreatedTask, xCoreID) \
    xTaskCreate((pvTaskCode), (pcName), (usStackDepth), (pvParameters), (uxPriority), (pxCreatedTask))
#endif
#ifndef tskNO_AFFINITY
#define tskNO_AFFINITY (-1)
#endif
