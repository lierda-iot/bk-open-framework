/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_SEMPHR_H
#define BK_OPEN_FRAMEWORK_FREERTOS_SEMPHR_H

#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bk_esp_sem *SemaphoreHandle_t;

typedef struct {
    uint64_t reserved[8];
} StaticSemaphore_t;

#if defined(BEKEN_PLATFORM)
#define xSemaphoreCreateBinary                bk_esp_xSemaphoreCreateBinary
#define xSemaphoreCreateCounting              bk_esp_xSemaphoreCreateCounting
#define xSemaphoreCreateMutex                 bk_esp_xSemaphoreCreateMutex
#define xSemaphoreCreateRecursiveMutex        bk_esp_xSemaphoreCreateRecursiveMutex
#define xSemaphoreCreateMutexStatic           bk_esp_xSemaphoreCreateMutexStatic
#define xSemaphoreCreateRecursiveMutexStatic  bk_esp_xSemaphoreCreateRecursiveMutexStatic
#define xSemaphoreTake                        bk_esp_xSemaphoreTake
#define xSemaphoreGive                        bk_esp_xSemaphoreGive
#define xSemaphoreTakeRecursive               bk_esp_xSemaphoreTakeRecursive
#define xSemaphoreGiveRecursive               bk_esp_xSemaphoreGiveRecursive
#define xSemaphoreGiveFromISR                 bk_esp_xSemaphoreGiveFromISR
#define xSemaphoreTakeFromISR                 bk_esp_xSemaphoreTakeFromISR
#define uxSemaphoreGetCount                   bk_esp_uxSemaphoreGetCount
#define vSemaphoreDelete                      bk_esp_vSemaphoreDelete
#endif

SemaphoreHandle_t xSemaphoreCreateBinary(void);
SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t uxMaxCount, UBaseType_t uxInitialCount);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void);
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *pxMutexBuffer);
SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *pxMutexBuffer);

BaseType_t xSemaphoreTake(SemaphoreHandle_t xSemaphore, TickType_t xTicksToWait);
BaseType_t xSemaphoreGive(SemaphoreHandle_t xSemaphore);
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t xMutex, TickType_t xTicksToWait);
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t xMutex);
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken);
BaseType_t xSemaphoreTakeFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken);
UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t xSemaphore);
void vSemaphoreDelete(SemaphoreHandle_t xSemaphore);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_SEMPHR_H */
