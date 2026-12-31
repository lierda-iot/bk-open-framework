/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <FreeRTOS.h>
#include <task.h>
/* ESP-IDF xTaskCreate() takes stack depth in bytes; standard FreeRTOS v10
 * (BK7259) takes StackType_t words (4B). Convert here for vendored airplay/. */
#ifndef BK_CP_FREERTOS_TASK_COMPAT_DEFINED
#define BK_CP_FREERTOS_TASK_COMPAT_DEFINED 1
static inline BaseType_t bk_cp_esp_xTaskCreate(TaskFunction_t pxTaskCode,
                                               const char *const pcName,
                                               const uint32_t ulStackDepthBytes,
                                               void *const pvParameters,
                                               UBaseType_t uxPriority,
                                               TaskHandle_t *const pxCreatedTask)
{
    configSTACK_DEPTH_TYPE words = (configSTACK_DEPTH_TYPE)(
        ((size_t)ulStackDepthBytes + sizeof(StackType_t) - 1U) / sizeof(StackType_t));
    return xTaskCreate(pxTaskCode, pcName, words, pvParameters, uxPriority, pxCreatedTask);
}
#undef xTaskCreate
#define xTaskCreate(pvTaskCode, pcName, usStackDepth, pvParameters, uxPriority, pxCreatedTask) \
    bk_cp_esp_xTaskCreate((pvTaskCode), (pcName), (usStackDepth), (pvParameters), (uxPriority), (pxCreatedTask))
#endif
