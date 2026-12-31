/* SPDX-License-Identifier: Apache-2.0 */
#if !defined(BEKEN_PLATFORM) && !BK_OF_TARGET_ARMINO
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "bk_port_mem.h"
#include "bk_port_os.h"

#if BK_OF_TARGET_ARMINO
#include <common/bk_include.h>
#include <os/os.h>
#else
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#endif

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"

#include <limits.h>
#include <string.h>

static inline uint32_t ticks_to_ms(TickType_t ticks)
{
    if (ticks == portMAX_DELAY) {
        return UINT32_MAX;
    }
    uint64_t ms = ((uint64_t)ticks * 1000ULL) / (uint64_t)configTICK_RATE_HZ;
    if (ticks > 0U && ms == 0ULL) {
        return 1U;
    }
    return (ms > UINT32_MAX) ? UINT32_MAX : (uint32_t)ms;
}

/* ============================================================================
 * 1. Critical section (portMUX_TYPE) & Port Queries
 * ============================================================================ */

#if BK_OF_TARGET_ARMINO
void bk_esp_port_enter_critical(portMUX_TYPE *mux)
{
    if (mux != NULL) {
        mux->lock = rtos_enter_critical();
    }
}

void bk_esp_port_exit_critical(portMUX_TYPE *mux)
{
    if (mux != NULL) {
        rtos_exit_critical(mux->lock);
    }
}

BaseType_t xPortInIsrContext(void)
{
    return rtos_is_in_interrupt_context() ? pdTRUE : pdFALSE;
}
#else
static pthread_mutex_t s_crit_mutex = PTHREAD_MUTEX_INITIALIZER;

void bk_esp_port_enter_critical(portMUX_TYPE *mux)
{
    (void)mux;
    (void)pthread_mutex_lock(&s_crit_mutex);
}

void bk_esp_port_exit_critical(portMUX_TYPE *mux)
{
    (void)mux;
    (void)pthread_mutex_unlock(&s_crit_mutex);
}

BaseType_t xPortInIsrContext(void)
{
    return pdFALSE;
}
#endif

size_t xPortGetFreeHeapSize(void)
{
    return heap_caps_get_free_size(MALLOC_CAP_DEFAULT);
}

/* ============================================================================
 * 2. Tasks (with task notification & safe vTaskDelete for long-running loops)
 * ============================================================================ */

#if BK_OF_TARGET_ARMINO

#define BK_ESP_MAX_TASKS 24U

typedef struct {
    TaskFunction_t fn;
    void *arg;
    char name[24];
    beken_thread_t native_thread;
    bk_port_sem_t notify_sem;
    volatile uint32_t notify_count;
    bool in_use;
} bk_esp_task_t;

static bk_esp_task_t *s_task_slots[BK_ESP_MAX_TASKS];

static void armino_register_task(bk_esp_task_t *t)
{
    uint32_t st = rtos_enter_critical();
    for (size_t i = 0; i < BK_ESP_MAX_TASKS; ++i) {
        if (s_task_slots[i] == t) {
            rtos_exit_critical(st);
            return;
        }
    }
    for (size_t i = 0; i < BK_ESP_MAX_TASKS; ++i) {
        if (s_task_slots[i] == NULL) {
            s_task_slots[i] = t;
            break;
        }
    }
    rtos_exit_critical(st);
}

static void armino_unregister_task(bk_esp_task_t *t)
{
    uint32_t st = rtos_enter_critical();
    for (size_t i = 0; i < BK_ESP_MAX_TASKS; ++i) {
        if (s_task_slots[i] == t) {
            s_task_slots[i] = NULL;
        }
    }
    rtos_exit_critical(st);
}

static bk_esp_task_t *armino_find_current_task(void)
{
    beken_thread_t cur = rtos_get_current_thread();
    bk_esp_task_t *found = NULL;
    uint32_t st = rtos_enter_critical();
    for (size_t i = 0; i < BK_ESP_MAX_TASKS; ++i) {
        if (s_task_slots[i] != NULL && s_task_slots[i]->native_thread == cur) {
            found = s_task_slots[i];
            break;
        }
    }
    rtos_exit_critical(st);
    return found;
}

static void armino_esp_task_entry(beken_thread_arg_t arg)
{
    bk_esp_task_t *t = (bk_esp_task_t *)arg;
    if (t != NULL) {
        t->native_thread = rtos_get_current_thread();
        armino_register_task(t);
        if (t->fn != NULL) {
            t->fn(t->arg);
        }
        armino_unregister_task(t);
        if (t->notify_sem != NULL) {
            bk_port_sem_destroy(t->notify_sem);
            t->notify_sem = NULL;
        }
        bk_port_free(t);
    }
    rtos_delete_thread(NULL);
}

static inline void bk_esp_task_check_cancel(void) {}

void vTaskDelay(const TickType_t xTicksToDelay)
{
    if (xTicksToDelay > 0U) {
        bk_port_sleep_ms(ticks_to_ms(xTicksToDelay));
    }
}

BaseType_t xTaskCreate(TaskFunction_t pvTaskCode,
                       const char *const pcName,
                       const uint32_t usStackDepth,
                       void *const pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *const pvCreatedTask)
{
    (void)uxPriority;
    if (pvTaskCode == NULL) {
        return pdFAIL;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)bk_port_calloc(
        1, sizeof(*t), BK_MEM_CAP_DEFAULT, "esp_task");
    if (t == NULL) {
        return pdFAIL;
    }
    t->fn = pvTaskCode;
    t->arg = pvParameters;
    t->in_use = true;
    if (pcName != NULL) {
        strncpy(t->name, pcName, sizeof(t->name) - 1U);
    } else {
        strncpy(t->name, "esp_task", sizeof(t->name) - 1U);
    }
    if (bk_port_sem_create((uint32_t)INT_MAX, 0U, &t->notify_sem) != BK_OK) {
        bk_port_free(t);
        return pdFAIL;
    }
    uint32_t stack_sz = usStackDepth >= 1024U ? usStackDepth : 4096U;
    if (rtos_create_thread(&t->native_thread,
                           BEKEN_DEFAULT_WORKER_PRIORITY,
                           t->name,
                           armino_esp_task_entry,
                           stack_sz,
                           (beken_thread_arg_t)t) != BK_OK) {
        bk_port_sem_destroy(t->notify_sem);
        bk_port_free(t);
        return pdFAIL;
    }
    armino_register_task(t);
    if (pvCreatedTask != NULL) {
        *pvCreatedTask = t;
    }
    return pdPASS;
}

void vTaskDelete(TaskHandle_t xTaskToDelete)
{
    if (xTaskToDelete == NULL) {
        bk_esp_task_t *cur = armino_find_current_task();
        if (cur != NULL) {
            armino_unregister_task(cur);
            if (cur->notify_sem != NULL) {
                bk_port_sem_destroy(cur->notify_sem);
                cur->notify_sem = NULL;
            }
            bk_port_free(cur);
        }
        rtos_delete_thread(NULL);
        return;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)xTaskToDelete;
    armino_unregister_task(t);
    if (t->native_thread != NULL) {
        rtos_delete_thread(&t->native_thread);
        t->native_thread = NULL;
    }
    if (t->notify_sem != NULL) {
        bk_port_sem_destroy(t->notify_sem);
        t->notify_sem = NULL;
    }
    bk_port_free(t);
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    bk_esp_task_t *cur = armino_find_current_task();
    return (cur != NULL) ? (TaskHandle_t)cur : (TaskHandle_t)rtos_get_current_thread();
}

BaseType_t xTaskNotifyGive(TaskHandle_t xTaskToNotify)
{
    if (xTaskToNotify == NULL) {
        return pdFALSE;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)xTaskToNotify;
    uint32_t st = rtos_enter_critical();
    t->notify_count++;
    rtos_exit_critical(st);
    (void)bk_port_sem_give(t->notify_sem);
    return pdTRUE;
}

uint32_t ulTaskNotifyTake(BaseType_t xClearCountOnExit, TickType_t xTicksToWait)
{
    bk_esp_task_t *t = armino_find_current_task();
    if (t == NULL || t->notify_sem == NULL) {
        return 0U;
    }
    if (bk_port_sem_take(t->notify_sem, ticks_to_ms(xTicksToWait)) != BK_OK) {
        return 0U;
    }
    uint32_t st = rtos_enter_critical();
    uint32_t prev = t->notify_count;
    if (xClearCountOnExit) {
        t->notify_count = 0U;
    } else if (t->notify_count > 0U) {
        t->notify_count--;
    }
    rtos_exit_critical(st);
    if (xClearCountOnExit) {
        while (bk_port_sem_take(t->notify_sem, 0U) == BK_OK) {
        }
    }
    return prev > 0U ? prev : 1U;
}

#else /* Host POSIX implementation */

typedef struct {
    TaskFunction_t fn;
    void *arg;
    char name[24];
    pthread_t pthread;
    pthread_mutex_t notify_mtx;
    pthread_cond_t notify_cond;
    uint32_t notify_val;
    _Atomic bool cancel_requested;
    bool detached;
} bk_esp_task_t;

static _Thread_local bk_esp_task_t *s_tls_cur_task = NULL;

static void bk_esp_task_check_cancel(void)
{
    bk_esp_task_t *t = s_tls_cur_task;
    if (t != NULL && atomic_load(&t->cancel_requested)) {
        pthread_exit(NULL);
    }
}

static void *host_esp_task_trampoline(void *arg)
{
    bk_esp_task_t *t = (bk_esp_task_t *)arg;
    s_tls_cur_task = t;
    if (t != NULL && t->fn != NULL) {
        t->fn(t->arg);
    }
    s_tls_cur_task = NULL;
    if (t != NULL && t->detached) {
        pthread_cond_destroy(&t->notify_cond);
        pthread_mutex_destroy(&t->notify_mtx);
        bk_port_free(t);
    }
    return NULL;
}

void vTaskDelay(const TickType_t xTicksToDelay)
{
    uint32_t rem = ticks_to_ms(xTicksToDelay);
    while (rem > 0U) {
        bk_esp_task_check_cancel();
        uint32_t slice = (rem > 10U) ? 10U : rem;
        bk_port_sleep_ms(slice);
        if (rem != UINT32_MAX) {
            rem -= slice;
        }
    }
    bk_esp_task_check_cancel();
}

BaseType_t xTaskCreate(TaskFunction_t pvTaskCode,
                       const char *const pcName,
                       const uint32_t usStackDepth,
                       void *const pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *const pvCreatedTask)
{
    (void)usStackDepth;
    (void)uxPriority;
    if (pvTaskCode == NULL) {
        return pdFAIL;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)bk_port_calloc(
        1, sizeof(*t), BK_MEM_CAP_DEFAULT, "esp_task");
    if (t == NULL) {
        return pdFAIL;
    }
    t->fn = pvTaskCode;
    t->arg = pvParameters;
    atomic_init(&t->cancel_requested, false);
    t->detached = (pvCreatedTask == NULL);
    if (pcName != NULL) {
        strncpy(t->name, pcName, sizeof(t->name) - 1U);
    } else {
        strncpy(t->name, "esp_task", sizeof(t->name) - 1U);
    }
    pthread_mutex_init(&t->notify_mtx, NULL);
    pthread_cond_init(&t->notify_cond, NULL);

    if (pthread_create(&t->pthread, NULL, host_esp_task_trampoline, t) != 0) {
        pthread_cond_destroy(&t->notify_cond);
        pthread_mutex_destroy(&t->notify_mtx);
        bk_port_free(t);
        return pdFAIL;
    }
    if (t->detached) {
        pthread_detach(t->pthread);
    } else {
        *pvCreatedTask = t;
    }
    return pdPASS;
}

void vTaskDelete(TaskHandle_t xTaskToDelete)
{
    if (xTaskToDelete == NULL) {
        if (s_tls_cur_task != NULL) {
            pthread_exit(NULL);
        }
        return;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)xTaskToDelete;
    if (t == s_tls_cur_task) {
        pthread_exit(NULL);
    }
    atomic_store(&t->cancel_requested, true);
    pthread_mutex_lock(&t->notify_mtx);
    pthread_cond_broadcast(&t->notify_cond);
    pthread_mutex_unlock(&t->notify_mtx);

    (void)pthread_join(t->pthread, NULL);
    pthread_cond_destroy(&t->notify_cond);
    pthread_mutex_destroy(&t->notify_mtx);
    bk_port_free(t);
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    if (s_tls_cur_task != NULL) {
        return (TaskHandle_t)s_tls_cur_task;
    }
    return (TaskHandle_t)(uintptr_t)pthread_self();
}

BaseType_t xTaskNotifyGive(TaskHandle_t xTaskToNotify)
{
    if (xTaskToNotify == NULL) {
        return pdFALSE;
    }
    bk_esp_task_t *t = (bk_esp_task_t *)xTaskToNotify;
    pthread_mutex_lock(&t->notify_mtx);
    t->notify_val++;
    pthread_cond_signal(&t->notify_cond);
    pthread_mutex_unlock(&t->notify_mtx);
    return pdTRUE;
}

uint32_t ulTaskNotifyTake(BaseType_t xClearCountOnExit, TickType_t xTicksToWait)
{
    bk_esp_task_t *t = s_tls_cur_task;
    if (t == NULL) {
        return 0U;
    }
    uint32_t timeout_ms = ticks_to_ms(xTicksToWait);
    uint64_t start_ms = bk_port_get_time_ms();

    pthread_mutex_lock(&t->notify_mtx);
    while (t->notify_val == 0U && !atomic_load(&t->cancel_requested)) {
        if (timeout_ms == 0U) {
            break;
        }
        if (timeout_ms != UINT32_MAX) {
            uint64_t elapsed = bk_port_get_time_ms() - start_ms;
            if (elapsed >= timeout_ms) {
                break;
            }
            uint64_t rem = timeout_ms - elapsed;
            uint64_t slice = (rem > 10ULL) ? 10ULL : rem;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += (time_t)(slice / 1000ULL);
            ts.tv_nsec += (long)((slice % 1000ULL) * 1000000ULL);
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            (void)pthread_cond_timedwait(&t->notify_cond, &t->notify_mtx, &ts);
        } else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 10L * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec += 1;
                ts.tv_nsec -= 1000000000L;
            }
            (void)pthread_cond_timedwait(&t->notify_cond, &t->notify_mtx, &ts);
        }
    }
    bool cancelled = atomic_load(&t->cancel_requested);
    uint32_t val = t->notify_val;
    if (!cancelled && val > 0U) {
        t->notify_val = xClearCountOnExit ? 0U : (val - 1U);
    }
    pthread_mutex_unlock(&t->notify_mtx);

    if (cancelled) {
        pthread_exit(NULL);
    }
    return val;
}

#endif

void vTaskDelayUntil(TickType_t *const pxPreviousWakeTime, const TickType_t xTimeIncrement)
{
    if (pxPreviousWakeTime == NULL) {
        return;
    }
    TickType_t target = *pxPreviousWakeTime + xTimeIncrement;
    TickType_t now = xTaskGetTickCount();
    if ((int32_t)(target - now) > 0) {
        vTaskDelay(target - now);
    }
    *pxPreviousWakeTime = target;
}

TickType_t xTaskGetTickCount(void)
{
    uint64_t ms = bk_port_get_time_ms();
    return (TickType_t)((ms * (uint64_t)configTICK_RATE_HZ) / 1000ULL);
}

TickType_t xTaskGetTickCountFromISR(void)
{
    return xTaskGetTickCount();
}

BaseType_t xTaskCreatePinnedToCore(TaskFunction_t pvTaskCode,
                                   const char *const pcName,
                                   const uint32_t usStackDepth,
                                   void *const pvParameters,
                                   UBaseType_t uxPriority,
                                   TaskHandle_t *const pvCreatedTask,
                                   const BaseType_t xCoreID)
{
    (void)xCoreID;
    return xTaskCreate(pvTaskCode, pcName, usStackDepth, pvParameters, uxPriority, pvCreatedTask);
}

char *pcTaskGetName(TaskHandle_t xTaskToQuery)
{
    if (xTaskToQuery == NULL) {
        return (char *)"main";
    }
    bk_esp_task_t *t = (bk_esp_task_t *)xTaskToQuery;
    return t->name;
}

/* Helper: cancellable semaphore wait on Host, direct wait on Armino */
static bk_err_t sem_take_cancellable(bk_port_sem_t sem, uint32_t timeout_ms)
{
#if BK_OF_TARGET_ARMINO
    return bk_port_sem_take(sem, timeout_ms);
#else
    if (timeout_ms <= 10U) {
        bk_esp_task_check_cancel();
        return bk_port_sem_take(sem, timeout_ms);
    }
    uint64_t start_ms = bk_port_get_time_ms();
    for (;;) {
        bk_esp_task_check_cancel();
        uint32_t slice = 10U;
        if (timeout_ms != UINT32_MAX) {
            uint64_t elapsed = bk_port_get_time_ms() - start_ms;
            if (elapsed >= timeout_ms) {
                return BK_ERR_TIMEOUT;
            }
            uint64_t rem = timeout_ms - elapsed;
            slice = (rem < 10ULL) ? (uint32_t)rem : 10U;
        }
        bk_err_t err = bk_port_sem_take(sem, slice);
        if (err == BK_OK) {
            return BK_OK;
        }
        bk_esp_task_check_cancel();
    }
#endif
}

/* ============================================================================
 * 3. Semaphores & Mutexes
 * ============================================================================ */

struct bk_esp_sem {
    bool is_mutex;
    bool is_static;
    UBaseType_t max_count;
    UBaseType_t count;
    bk_port_mutex_t mtx;
    bk_port_sem_t sem;
};

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return xSemaphoreCreateCounting(1U, 0U);
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t uxMaxCount, UBaseType_t uxInitialCount)
{
    uint32_t clamped_max = (uxMaxCount > (UBaseType_t)INT_MAX)
                               ? (uint32_t)INT_MAX
                               : (uint32_t)uxMaxCount;
    if (clamped_max == 0U || uxInitialCount > clamped_max) {
        return NULL;
    }
    struct bk_esp_sem *s = (struct bk_esp_sem *)bk_port_calloc(
        1, sizeof(*s), BK_MEM_CAP_DEFAULT, "esp_sem");
    if (s == NULL) {
        return NULL;
    }
    s->is_mutex = false;
    s->max_count = clamped_max;
    s->count = uxInitialCount;
    if (bk_port_sem_create(clamped_max, (uint32_t)uxInitialCount, &s->sem) != BK_OK) {
        bk_port_free(s);
        return NULL;
    }
    return s;
}

static SemaphoreHandle_t create_mutex_common(bool recursive)
{
    struct bk_esp_sem *s = (struct bk_esp_sem *)bk_port_calloc(
        1, sizeof(*s), BK_MEM_CAP_DEFAULT, "esp_mtx");
    if (s == NULL) {
        return NULL;
    }
    s->is_mutex = true;
    s->max_count = 1U;
    s->count = 1U;
    if (bk_port_mutex_create(recursive, &s->mtx) != BK_OK) {
        bk_port_free(s);
        return NULL;
    }
    return s;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return create_mutex_common(false);
}

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    return create_mutex_common(true);
}

static SemaphoreHandle_t create_mutex_static_common(bool recursive, StaticSemaphore_t *pxMutexBuffer)
{
    if (pxMutexBuffer == NULL) {
        return NULL;
    }
    _Static_assert(sizeof(StaticSemaphore_t) >= sizeof(struct bk_esp_sem),
                   "StaticSemaphore_t too small for bk_esp_sem");
    struct bk_esp_sem *s = (struct bk_esp_sem *)(void *)pxMutexBuffer;
    memset(s, 0, sizeof(*s));
    s->is_mutex = true;
    s->is_static = true;
    s->max_count = 1U;
    s->count = 1U;
    if (bk_port_mutex_create(recursive, &s->mtx) != BK_OK) {
        return NULL;
    }
    return s;
}

SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *pxMutexBuffer)
{
    return create_mutex_static_common(false, pxMutexBuffer);
}

SemaphoreHandle_t xSemaphoreCreateRecursiveMutexStatic(StaticSemaphore_t *pxMutexBuffer)
{
    return create_mutex_static_common(true, pxMutexBuffer);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t xSemaphore, TickType_t xTicksToWait)
{
    if (xSemaphore == NULL) {
        return pdFALSE;
    }
    uint32_t ms = ticks_to_ms(xTicksToWait);
    bk_err_t err = xSemaphore->is_mutex
                       ? bk_port_mutex_lock(xSemaphore->mtx, ms)
                       : sem_take_cancellable(xSemaphore->sem, ms);
    if (err == BK_OK) {
        if (xSemaphore->is_mutex) {
            xSemaphore->count = 0U;
        } else {
            portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
            portENTER_CRITICAL(&mux);
            if (xSemaphore->count > 0U) {
                xSemaphore->count--;
            }
            portEXIT_CRITICAL(&mux);
        }
        return pdTRUE;
    }
    return pdFALSE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t xSemaphore)
{
    if (xSemaphore == NULL) {
        return pdFALSE;
    }
    if (xSemaphore->is_mutex) {
        xSemaphore->count = 1U;
        return (bk_port_mutex_unlock(xSemaphore->mtx) == BK_OK) ? pdTRUE : pdFALSE;
    }
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&mux);
    if (xSemaphore->count >= xSemaphore->max_count) {
        portEXIT_CRITICAL(&mux);
        return pdFALSE;
    }
    xSemaphore->count++;
    portEXIT_CRITICAL(&mux);
    if (bk_port_sem_give(xSemaphore->sem) != BK_OK) {
        portENTER_CRITICAL(&mux);
        if (xSemaphore->count > 0U) {
            xSemaphore->count--;
        }
        portEXIT_CRITICAL(&mux);
        return pdFALSE;
    }
    return pdTRUE;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t xMutex, TickType_t xTicksToWait)
{
    return xSemaphoreTake(xMutex, xTicksToWait);
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t xMutex)
{
    return xSemaphoreGive(xMutex);
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken)
{
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = pdFALSE;
    }
    if (xSemaphore == NULL || xSemaphore->is_mutex) {
        return pdFALSE;
    }
    return xSemaphoreGive(xSemaphore);
}

BaseType_t xSemaphoreTakeFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken)
{
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = pdFALSE;
    }
    if (xSemaphore == NULL || xSemaphore->is_mutex) {
        return pdFALSE;
    }
    if (bk_port_sem_take(xSemaphore->sem, 0U) == BK_OK) {
        portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
        portENTER_CRITICAL(&mux);
        if (xSemaphore->count > 0U) {
            xSemaphore->count--;
        }
        portEXIT_CRITICAL(&mux);
        return pdTRUE;
    }
    return pdFALSE;
}

UBaseType_t uxSemaphoreGetCount(SemaphoreHandle_t xSemaphore)
{
    if (xSemaphore == NULL) {
        return 0U;
    }
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&mux);
    UBaseType_t cnt = xSemaphore->count;
    portEXIT_CRITICAL(&mux);
    return cnt;
}

void vSemaphoreDelete(SemaphoreHandle_t xSemaphore)
{
    if (xSemaphore == NULL) {
        return;
    }
    bool is_static = xSemaphore->is_static;
    if (xSemaphore->is_mutex) {
        bk_port_mutex_destroy(xSemaphore->mtx);
    } else {
        bk_port_sem_destroy(xSemaphore->sem);
    }
    if (!is_static) {
        bk_port_free(xSemaphore);
    }
}

/* ============================================================================
 * 4. Queues (ISR-safe ring buffer backed by critical section + bk_port_sem)
 * ============================================================================ */

struct bk_esp_queue {
    uint8_t *buf;
    size_t capacity;
    size_t item_size;
    size_t head;
    size_t tail;
    size_t count;
    portMUX_TYPE crit;
    bk_port_sem_t items_avail;
    bk_port_sem_t spaces_avail;
};

QueueHandle_t xQueueCreate(UBaseType_t uxQueueLength, UBaseType_t uxItemSize)
{
    if (uxQueueLength == 0U || uxQueueLength > (UBaseType_t)INT_MAX) {
        return NULL;
    }
    struct bk_esp_queue *q = (struct bk_esp_queue *)bk_port_calloc(
        1, sizeof(*q), BK_MEM_CAP_DEFAULT, "esp_queue");
    if (q == NULL) {
        return NULL;
    }
    q->capacity = uxQueueLength;
    q->item_size = uxItemSize;
    q->crit = (portMUX_TYPE)portMUX_INITIALIZER_UNLOCKED;
    if (uxItemSize > 0U) {
        q->buf = (uint8_t *)bk_port_calloc(uxQueueLength, uxItemSize, BK_MEM_CAP_DEFAULT, "esp_qbuf");
        if (q->buf == NULL) {
            bk_port_free(q);
            return NULL;
        }
    }
    if (bk_port_sem_create((uint32_t)uxQueueLength, 0U, &q->items_avail) != BK_OK ||
        bk_port_sem_create((uint32_t)uxQueueLength, (uint32_t)uxQueueLength, &q->spaces_avail) != BK_OK) {
        if (q->spaces_avail) bk_port_sem_destroy(q->spaces_avail);
        if (q->items_avail) bk_port_sem_destroy(q->items_avail);
        bk_port_free(q->buf);
        bk_port_free(q);
        return NULL;
    }
    return q;
}

static BaseType_t queue_push_common(QueueHandle_t xQueue,
                                    const void *pvItemToQueue,
                                    TickType_t xTicksToWait,
                                    bool to_front,
                                    bool from_isr)
{
    if (xQueue == NULL || (xQueue->item_size > 0U && pvItemToQueue == NULL)) {
        return pdFALSE;
    }
    bk_err_t take_err = from_isr
                            ? bk_port_sem_take(xQueue->spaces_avail, 0U)
                            : sem_take_cancellable(xQueue->spaces_avail, ticks_to_ms(xTicksToWait));
    if (take_err != BK_OK) {
        return pdFALSE;
    }
    portENTER_CRITICAL(&xQueue->crit);
    if (to_front) {
        xQueue->head = (xQueue->head == 0U) ? (xQueue->capacity - 1U) : (xQueue->head - 1U);
        if (xQueue->item_size > 0U) {
            memcpy(xQueue->buf + xQueue->head * xQueue->item_size, pvItemToQueue, xQueue->item_size);
        }
    } else {
        if (xQueue->item_size > 0U) {
            memcpy(xQueue->buf + xQueue->tail * xQueue->item_size, pvItemToQueue, xQueue->item_size);
        }
        xQueue->tail = (xQueue->tail + 1U) % xQueue->capacity;
    }
    xQueue->count++;
    portEXIT_CRITICAL(&xQueue->crit);
    (void)bk_port_sem_give(xQueue->items_avail);
    return pdTRUE;
}

BaseType_t xQueueSend(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait)
{
    return queue_push_common(xQueue, pvItemToQueue, xTicksToWait, false, false);
}

BaseType_t xQueueSendToBack(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait)
{
    return queue_push_common(xQueue, pvItemToQueue, xTicksToWait, false, false);
}

BaseType_t xQueueSendToFront(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait)
{
    return queue_push_common(xQueue, pvItemToQueue, xTicksToWait, true, false);
}

BaseType_t xQueueSendFromISR(QueueHandle_t xQueue,
                             const void *pvItemToQueue,
                             BaseType_t *pxHigherPriorityTaskWoken)
{
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = pdFALSE;
    }
    return queue_push_common(xQueue, pvItemToQueue, 0U, false, true);
}

BaseType_t xQueueReceive(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait)
{
    if (xQueue == NULL || (xQueue->item_size > 0U && pvBuffer == NULL)) {
        return pdFALSE;
    }
    if (sem_take_cancellable(xQueue->items_avail, ticks_to_ms(xTicksToWait)) != BK_OK) {
        return pdFALSE;
    }
    portENTER_CRITICAL(&xQueue->crit);
    if (xQueue->item_size > 0U) {
        memcpy(pvBuffer, xQueue->buf + xQueue->head * xQueue->item_size, xQueue->item_size);
    }
    xQueue->head = (xQueue->head + 1U) % xQueue->capacity;
    xQueue->count--;
    portEXIT_CRITICAL(&xQueue->crit);
    (void)bk_port_sem_give(xQueue->spaces_avail);
    return pdTRUE;
}

BaseType_t xQueuePeek(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait)
{
    if (xQueue == NULL || (xQueue->item_size > 0U && pvBuffer == NULL)) {
        return pdFALSE;
    }
    if (sem_take_cancellable(xQueue->items_avail, ticks_to_ms(xTicksToWait)) != BK_OK) {
        return pdFALSE;
    }
    portENTER_CRITICAL(&xQueue->crit);
    if (xQueue->item_size > 0U) {
        memcpy(pvBuffer, xQueue->buf + xQueue->head * xQueue->item_size, xQueue->item_size);
    }
    portEXIT_CRITICAL(&xQueue->crit);
    (void)bk_port_sem_give(xQueue->items_avail);
    return pdTRUE;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t xQueue)
{
    if (xQueue == NULL) {
        return 0U;
    }
    portENTER_CRITICAL(&xQueue->crit);
    UBaseType_t n = (UBaseType_t)xQueue->count;
    portEXIT_CRITICAL(&xQueue->crit);
    return n;
}

UBaseType_t uxQueueSpacesAvailable(QueueHandle_t xQueue)
{
    if (xQueue == NULL) {
        return 0U;
    }
    portENTER_CRITICAL(&xQueue->crit);
    UBaseType_t n = (xQueue->capacity >= xQueue->count)
                        ? (UBaseType_t)(xQueue->capacity - xQueue->count)
                        : 0U;
    portEXIT_CRITICAL(&xQueue->crit);
    return n;
}

BaseType_t xQueueReset(QueueHandle_t xQueue)
{
    if (xQueue == NULL) {
        return pdFALSE;
    }
    while (bk_port_sem_take(xQueue->items_avail, 0U) == BK_OK) {
        (void)bk_port_sem_give(xQueue->spaces_avail);
    }
    portENTER_CRITICAL(&xQueue->crit);
    xQueue->head = 0U;
    xQueue->tail = 0U;
    xQueue->count = 0U;
    portEXIT_CRITICAL(&xQueue->crit);
    return pdTRUE;
}

void vQueueDelete(QueueHandle_t xQueue)
{
    if (xQueue == NULL) {
        return;
    }
    bk_port_sem_destroy(xQueue->spaces_avail);
    bk_port_sem_destroy(xQueue->items_avail);
    bk_port_free(xQueue->buf);
    bk_port_free(xQueue);
}

void vQueueAddToRegistry(QueueHandle_t xQueue, const char *pcQueueName)
{
    (void)xQueue;
    (void)pcQueueName;
}

/* ============================================================================
 * 5. Software Timers (backed by esp_timer)
 * ============================================================================ */

struct bk_esp_rtos_timer {
    esp_timer_handle_t esp_tmr;
    TimerCallbackFunction_t cb;
    void *timer_id;
    uint64_t period_us;
    bool auto_reload;
};

static void *s_timer_daemon_handle = NULL;

static void rtos_timer_trampoline(void *arg)
{
    s_timer_daemon_handle = xTaskGetCurrentTaskHandle();
    struct bk_esp_rtos_timer *t = (struct bk_esp_rtos_timer *)arg;
    if (t != NULL && t->cb != NULL) {
        t->cb(t);
    }
}

void *xTimerGetTimerDaemonTaskHandle(void)
{
    return s_timer_daemon_handle;
}

TimerHandle_t xTimerCreate(const char *const pcTimerName,
                           const TickType_t xTimerPeriodInTicks,
                           const UBaseType_t uxAutoReload,
                           void *const pvTimerID,
                           TimerCallbackFunction_t pxCallbackFunction)
{
    if (xTimerPeriodInTicks == 0U || pxCallbackFunction == NULL) {
        return NULL;
    }
    struct bk_esp_rtos_timer *t = (struct bk_esp_rtos_timer *)bk_port_calloc(
        1, sizeof(*t), BK_MEM_CAP_DEFAULT, "esp_rtos_tmr");
    if (t == NULL) {
        return NULL;
    }
    t->cb = pxCallbackFunction;
    t->timer_id = pvTimerID;
    t->auto_reload = (uxAutoReload != 0U);
    t->period_us = (uint64_t)ticks_to_ms(xTimerPeriodInTicks) * 1000ULL;
    if (t->period_us == 0ULL) {
        t->period_us = 1000ULL;
    }
    esp_timer_create_args_t args = {
        .callback = rtos_timer_trampoline,
        .arg = t,
        .dispatch_method = ESP_TIMER_TASK,
        .name = pcTimerName != NULL ? pcTimerName : "rtos_tmr",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &t->esp_tmr) != ESP_OK) {
        bk_port_free(t);
        return NULL;
    }
    return t;
}

BaseType_t xTimerStart(TimerHandle_t xTimer, TickType_t xTicksToWait)
{
    (void)xTicksToWait;
    if (xTimer == NULL) {
        return pdFAIL;
    }
    if (esp_timer_is_active(xTimer->esp_tmr)) {
        (void)esp_timer_stop(xTimer->esp_tmr);
    }
    esp_err_t err = xTimer->auto_reload
                        ? esp_timer_start_periodic(xTimer->esp_tmr, xTimer->period_us)
                        : esp_timer_start_once(xTimer->esp_tmr, xTimer->period_us);
    return (err == ESP_OK) ? pdPASS : pdFAIL;
}

BaseType_t xTimerStop(TimerHandle_t xTimer, TickType_t xTicksToWait)
{
    (void)xTicksToWait;
    if (xTimer == NULL) {
        return pdFAIL;
    }
    if (esp_timer_is_active(xTimer->esp_tmr)) {
        (void)esp_timer_stop(xTimer->esp_tmr);
    }
    return pdPASS;
}

BaseType_t xTimerReset(TimerHandle_t xTimer, TickType_t xTicksToWait)
{
    return xTimerStart(xTimer, xTicksToWait);
}

BaseType_t xTimerChangePeriod(TimerHandle_t xTimer, TickType_t xNewPeriod, TickType_t xTicksToWait)
{
    if (xTimer == NULL || xNewPeriod == 0U) {
        return pdFAIL;
    }
    xTimer->period_us = (uint64_t)ticks_to_ms(xNewPeriod) * 1000ULL;
    if (xTimer->period_us == 0ULL) {
        xTimer->period_us = 1000ULL;
    }
    return xTimerStart(xTimer, xTicksToWait);
}

BaseType_t xTimerIsTimerActive(TimerHandle_t xTimer)
{
    if (xTimer == NULL) {
        return pdFALSE;
    }
    return esp_timer_is_active(xTimer->esp_tmr) ? pdTRUE : pdFALSE;
}

void *pvTimerGetTimerID(const TimerHandle_t xTimer)
{
    return xTimer != NULL ? xTimer->timer_id : NULL;
}

void vTimerSetTimerID(TimerHandle_t xTimer, void *pvNewID)
{
    if (xTimer != NULL) {
        xTimer->timer_id = pvNewID;
    }
}

BaseType_t xTimerDelete(TimerHandle_t xTimer, TickType_t xTicksToWait)
{
    (void)xTicksToWait;
    if (xTimer == NULL) {
        return pdFAIL;
    }
    if (esp_timer_is_active(xTimer->esp_tmr)) {
        (void)esp_timer_stop(xTimer->esp_tmr);
    }
    (void)esp_timer_delete(xTimer->esp_tmr);
    bk_port_free(xTimer);
    return pdPASS;
}

/* ============================================================================
 * 6. Event Groups
 * ============================================================================ */

struct bk_esp_event_group {
    EventBits_t bits;
    bk_port_mutex_t lock;
};

EventGroupHandle_t xEventGroupCreate(void)
{
    struct bk_esp_event_group *eg = (struct bk_esp_event_group *)bk_port_calloc(
        1, sizeof(*eg), BK_MEM_CAP_DEFAULT, "esp_eg");
    if (eg == NULL) {
        return NULL;
    }
    if (bk_port_mutex_create(false, &eg->lock) != BK_OK) {
        bk_port_free(eg);
        return NULL;
    }
    return eg;
}

EventBits_t xEventGroupSetBits(EventGroupHandle_t xEventGroup, const EventBits_t uxBitsToSet)
{
    if (xEventGroup == NULL) {
        return 0U;
    }
    (void)bk_port_mutex_lock(xEventGroup->lock, UINT32_MAX);
    xEventGroup->bits |= uxBitsToSet;
    EventBits_t ret = xEventGroup->bits;
    (void)bk_port_mutex_unlock(xEventGroup->lock);
    return ret;
}

EventBits_t xEventGroupClearBits(EventGroupHandle_t xEventGroup, const EventBits_t uxBitsToClear)
{
    if (xEventGroup == NULL) {
        return 0U;
    }
    (void)bk_port_mutex_lock(xEventGroup->lock, UINT32_MAX);
    EventBits_t prev = xEventGroup->bits;
    xEventGroup->bits &= ~uxBitsToClear;
    (void)bk_port_mutex_unlock(xEventGroup->lock);
    return prev;
}

EventBits_t xEventGroupGetBits(EventGroupHandle_t xEventGroup)
{
    if (xEventGroup == NULL) {
        return 0U;
    }
    (void)bk_port_mutex_lock(xEventGroup->lock, UINT32_MAX);
    EventBits_t ret = xEventGroup->bits;
    (void)bk_port_mutex_unlock(xEventGroup->lock);
    return ret;
}

EventBits_t xEventGroupWaitBits(EventGroupHandle_t xEventGroup,
                                const EventBits_t uxBitsToWaitFor,
                                const BaseType_t xClearOnExit,
                                const BaseType_t xWaitForAllBits,
                                TickType_t xTicksToWait)
{
    if (xEventGroup == NULL || uxBitsToWaitFor == 0U) {
        return 0U;
    }
    uint64_t start_ms = bk_port_get_time_ms();
    uint32_t timeout_ms = ticks_to_ms(xTicksToWait);

    for (;;) {
        bk_esp_task_check_cancel();
        (void)bk_port_mutex_lock(xEventGroup->lock, UINT32_MAX);
        EventBits_t cur = xEventGroup->bits;
        bool matched = xWaitForAllBits ? ((cur & uxBitsToWaitFor) == uxBitsToWaitFor)
                                       : ((cur & uxBitsToWaitFor) != 0U);
        if (matched) {
            if (xClearOnExit) {
                xEventGroup->bits &= ~uxBitsToWaitFor;
            }
            (void)bk_port_mutex_unlock(xEventGroup->lock);
            return cur;
        }
        (void)bk_port_mutex_unlock(xEventGroup->lock);

        if (timeout_ms == 0U) {
            return cur;
        }
        if (timeout_ms != UINT32_MAX && (bk_port_get_time_ms() - start_ms) >= timeout_ms) {
            return xEventGroupGetBits(xEventGroup);
        }
        bk_port_sleep_ms(1U);
    }
}

void vEventGroupDelete(EventGroupHandle_t xEventGroup)
{
    if (xEventGroup == NULL) {
        return;
    }
    bk_port_mutex_destroy(xEventGroup->lock);
    bk_port_free(xEventGroup);
}
