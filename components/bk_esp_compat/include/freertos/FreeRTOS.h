/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_FREERTOS_H
#define BK_OPEN_FRAMEWORK_FREERTOS_H

#include <assert.h>
#if !defined(__cplusplus) && !defined(static_assert)
#define static_assert _Static_assert
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if __has_include(<sys/lock.h>)
#include <sys/lock.h>
#endif
#include "esp_bit_defs.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t TickType_t;
typedef int32_t BaseType_t;
typedef uint32_t UBaseType_t;
typedef uint8_t StackType_t;

#ifndef pdFALSE
#define pdFALSE ((BaseType_t)0)
#endif
#ifndef pdTRUE
#define pdTRUE ((BaseType_t)1)
#endif
#ifndef pdPASS
#define pdPASS (pdTRUE)
#endif
#ifndef pdFAIL
#define pdFAIL ((BaseType_t)0)
#endif
#ifndef errQUEUE_EMPTY
#define errQUEUE_EMPTY ((BaseType_t)0)
#endif
#ifndef errQUEUE_FULL
#define errQUEUE_FULL  ((BaseType_t)0)
#endif

#ifndef configTICK_RATE_HZ
#define configTICK_RATE_HZ 1000U
#endif
#ifndef portTICK_PERIOD_MS
#define portTICK_PERIOD_MS ((TickType_t)(1000U / configTICK_RATE_HZ))
#endif
#ifndef portMAX_DELAY
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFUL)
#endif

#ifndef pdMS_TO_TICKS
#define pdMS_TO_TICKS(xTimeInMs) \
    ((TickType_t)(((uint64_t)(xTimeInMs) * (uint64_t)configTICK_RATE_HZ) / 1000ULL))
#endif

typedef struct {
    volatile uint32_t lock;
} portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED { 0U }

void bk_esp_port_enter_critical(portMUX_TYPE *mux);
void bk_esp_port_exit_critical(portMUX_TYPE *mux);

#define portENTER_CRITICAL(mux)      bk_esp_port_enter_critical(mux)
#define portEXIT_CRITICAL(mux)       bk_esp_port_exit_critical(mux)
#define portENTER_CRITICAL_ISR(mux)  bk_esp_port_enter_critical(mux)
#define portEXIT_CRITICAL_ISR(mux)   bk_esp_port_exit_critical(mux)
#define portENTER_CRITICAL_SAFE(mux) bk_esp_port_enter_critical(mux)
#define portEXIT_CRITICAL_SAFE(mux)  bk_esp_port_exit_critical(mux)

#define taskENTER_CRITICAL(mux)      portENTER_CRITICAL(mux)
#define taskEXIT_CRITICAL(mux)       portEXIT_CRITICAL(mux)

#define portYIELD()                  ((void)0)
#define portYIELD_FROM_ISR(...)      ((void)0)

#if defined(BEKEN_PLATFORM)
#define xPortInIsrContext            bk_esp_xPortInIsrContext
#define xPortGetFreeHeapSize         bk_esp_xPortGetFreeHeapSize
#endif

BaseType_t xPortInIsrContext(void);
size_t xPortGetFreeHeapSize(void);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_FREERTOS_H */
