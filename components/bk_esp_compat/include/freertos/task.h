/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_TASK_H
#define BK_OPEN_FRAMEWORK_FREERTOS_TASK_H

#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *TaskHandle_t;
typedef void (*TaskFunction_t)(void *pvParameters);

#define tskIDLE_PRIORITY ((UBaseType_t)0U)
#define tskNO_AFFINITY   (0x7FFFFFFF)

#if defined(BEKEN_PLATFORM)
#define vTaskDelay                 bk_esp_vTaskDelay
#define vTaskDelayUntil            bk_esp_vTaskDelayUntil
#define xTaskGetTickCount          bk_esp_xTaskGetTickCount
#define xTaskGetTickCountFromISR   bk_esp_xTaskGetTickCountFromISR
#define xTaskCreate                bk_esp_xTaskCreate
#define xTaskCreatePinnedToCore    bk_esp_xTaskCreatePinnedToCore
#define vTaskDelete                bk_esp_vTaskDelete
#define pcTaskGetName              bk_esp_pcTaskGetName
#define xTaskGetCurrentTaskHandle  bk_esp_xTaskGetCurrentTaskHandle
#define xTaskNotifyGive            bk_esp_xTaskNotifyGive
#define ulTaskNotifyTake           bk_esp_ulTaskNotifyTake
#endif

void vTaskDelay(const TickType_t xTicksToDelay);
void vTaskDelayUntil(TickType_t *const pxPreviousWakeTime, const TickType_t xTimeIncrement);
TickType_t xTaskGetTickCount(void);
TickType_t xTaskGetTickCountFromISR(void);

BaseType_t xTaskCreate(TaskFunction_t pvTaskCode,
                       const char *const pcName,
                       const uint32_t usStackDepth,
                       void *const pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *const pvCreatedTask);

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t pvTaskCode,
                                   const char *const pcName,
                                   const uint32_t usStackDepth,
                                   void *const pvParameters,
                                   UBaseType_t uxPriority,
                                   TaskHandle_t *const pvCreatedTask,
                                   const BaseType_t xCoreID);

void vTaskDelete(TaskHandle_t xTaskToDelete);
char *pcTaskGetName(TaskHandle_t xTaskToQuery);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
BaseType_t xTaskNotifyGive(TaskHandle_t xTaskToNotify);
uint32_t ulTaskNotifyTake(BaseType_t xClearCountOnExit, TickType_t xTicksToWait);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_TASK_H */
