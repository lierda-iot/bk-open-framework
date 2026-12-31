/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_QUEUE_H
#define BK_OPEN_FRAMEWORK_FREERTOS_QUEUE_H

#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bk_esp_queue *QueueHandle_t;

#if defined(BEKEN_PLATFORM)
#define xQueueCreate             bk_esp_xQueueCreate
#define xQueueSend               bk_esp_xQueueSend
#define xQueueSendToBack         bk_esp_xQueueSendToBack
#define xQueueSendToFront        bk_esp_xQueueSendToFront
#define xQueueSendFromISR        bk_esp_xQueueSendFromISR
#define xQueueReceive            bk_esp_xQueueReceive
#define xQueuePeek               bk_esp_xQueuePeek
#define uxQueueMessagesWaiting   bk_esp_uxQueueMessagesWaiting
#define uxQueueSpacesAvailable   bk_esp_uxQueueSpacesAvailable
#define xQueueReset              bk_esp_xQueueReset
#define vQueueDelete             bk_esp_vQueueDelete
#define vQueueAddToRegistry      bk_esp_vQueueAddToRegistry
#endif

QueueHandle_t xQueueCreate(UBaseType_t uxQueueLength, UBaseType_t uxItemSize);
BaseType_t xQueueSend(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait);
BaseType_t xQueueSendToBack(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait);
BaseType_t xQueueSendToFront(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait);
BaseType_t xQueueSendFromISR(QueueHandle_t xQueue, const void *pvItemToQueue, BaseType_t *pxHigherPriorityTaskWoken);
BaseType_t xQueueReceive(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait);
BaseType_t xQueuePeek(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait);
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t xQueue);
UBaseType_t uxQueueSpacesAvailable(QueueHandle_t xQueue);
BaseType_t xQueueReset(QueueHandle_t xQueue);
void vQueueDelete(QueueHandle_t xQueue);
void vQueueAddToRegistry(QueueHandle_t xQueue, const char *pcQueueName);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_QUEUE_H */
