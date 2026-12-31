/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_EVENT_GROUPS_H
#define BK_OPEN_FRAMEWORK_FREERTOS_EVENT_GROUPS_H

#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t EventBits_t;
typedef struct bk_esp_event_group *EventGroupHandle_t;

#if defined(BEKEN_PLATFORM)
#define xEventGroupCreate    bk_esp_xEventGroupCreate
#define xEventGroupSetBits   bk_esp_xEventGroupSetBits
#define xEventGroupClearBits bk_esp_xEventGroupClearBits
#define xEventGroupGetBits   bk_esp_xEventGroupGetBits
#define xEventGroupWaitBits  bk_esp_xEventGroupWaitBits
#define vEventGroupDelete    bk_esp_vEventGroupDelete
#endif

EventGroupHandle_t xEventGroupCreate(void);
EventBits_t xEventGroupSetBits(EventGroupHandle_t xEventGroup, const EventBits_t uxBitsToSet);
EventBits_t xEventGroupClearBits(EventGroupHandle_t xEventGroup, const EventBits_t uxBitsToClear);
EventBits_t xEventGroupGetBits(EventGroupHandle_t xEventGroup);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t xEventGroup,
                                const EventBits_t uxBitsToWaitFor,
                                const BaseType_t xClearOnExit,
                                const BaseType_t xWaitForAllBits,
                                TickType_t xTicksToWait);
void vEventGroupDelete(EventGroupHandle_t xEventGroup);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_EVENT_GROUPS_H */
