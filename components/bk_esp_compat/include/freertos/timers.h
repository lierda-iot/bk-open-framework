/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_TIMERS_H
#define BK_OPEN_FRAMEWORK_FREERTOS_TIMERS_H

#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bk_esp_rtos_timer *TimerHandle_t;
typedef void (*TimerCallbackFunction_t)(TimerHandle_t xTimer);

#if defined(BEKEN_PLATFORM)
#define xTimerCreate                   bk_esp_xTimerCreate
#define xTimerStart                    bk_esp_xTimerStart
#define xTimerStop                     bk_esp_xTimerStop
#define xTimerReset                    bk_esp_xTimerReset
#define xTimerChangePeriod             bk_esp_xTimerChangePeriod
#define xTimerIsTimerActive            bk_esp_xTimerIsTimerActive
#define pvTimerGetTimerID              bk_esp_pvTimerGetTimerID
#define vTimerSetTimerID               bk_esp_vTimerSetTimerID
#define xTimerDelete                   bk_esp_xTimerDelete
#define xTimerGetTimerDaemonTaskHandle bk_esp_xTimerGetTimerDaemonTaskHandle
#endif

TimerHandle_t xTimerCreate(const char *const pcTimerName,
                           const TickType_t xTimerPeriodInTicks,
                           const UBaseType_t uxAutoReload,
                           void *const pvTimerID,
                           TimerCallbackFunction_t pxCallbackFunction);

BaseType_t xTimerStart(TimerHandle_t xTimer, TickType_t xTicksToWait);
BaseType_t xTimerStop(TimerHandle_t xTimer, TickType_t xTicksToWait);
BaseType_t xTimerReset(TimerHandle_t xTimer, TickType_t xTicksToWait);
BaseType_t xTimerChangePeriod(TimerHandle_t xTimer, TickType_t xNewPeriod, TickType_t xTicksToWait);
BaseType_t xTimerIsTimerActive(TimerHandle_t xTimer);
void *pvTimerGetTimerID(const TimerHandle_t xTimer);
void vTimerSetTimerID(TimerHandle_t xTimer, void *pvNewID);
BaseType_t xTimerDelete(TimerHandle_t xTimer, TickType_t xTicksToWait);
void *xTimerGetTimerDaemonTaskHandle(void);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_TIMERS_H */
