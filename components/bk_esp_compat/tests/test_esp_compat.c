/* SPDX-License-Identifier: Apache-2.0 */
#include "driver/gpio.h"
#include "esp_bit_defs.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "led_indicator.h"
#include "mock_esp_comp.h"
#include "nvs_flash.h"

#include "../../../tests/host_check.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

ESP_EVENT_DEFINE_BASE(TEST_APP_EVENTS);
ESP_EVENT_DEFINE_BASE(TEST_DEFAULT_EVENTS);

static atomic_int g_auto_once_hits = 0;
static atomic_int g_auto_periodic_hits = 0;
static atomic_int g_rtos_timer_hits = 0;
static atomic_int g_gpio_isr_hits = 0;

static void step_timer_cb(void *arg)
{
    int *cnt = (int *)arg;
    (*cnt)++;
}

static void auto_once_cb(void *arg)
{
    (void)arg;
    atomic_fetch_add(&g_auto_once_hits, 1);
}

static void auto_periodic_cb(void *arg)
{
    (void)arg;
    atomic_fetch_add(&g_auto_periodic_hits, 1);
}

static void rtos_timer_cb(TimerHandle_t xTimer)
{
    int *id = (int *)pvTimerGetTimerID(xTimer);
    if (id != NULL && *id == 77) {
        atomic_fetch_add(&g_rtos_timer_hits, 1);
    }
}

static void on_esp_evt_rx(void *arg,
                          esp_event_base_t base,
                          int32_t event_id,
                          void *event_data)
{
    CHECK(base != NULL);
    CHECK(event_id == 42 || event_id == 7);
    uint32_t *val = (uint32_t *)event_data;
    int *out = (int *)arg;
    *out += (int)(*val);
}

static void mock_gpio_isr(void *arg)
{
    int *pin = (int *)arg;
    if (pin != NULL && *pin == GPIO_NUM_12) {
        atomic_fetch_add(&g_gpio_isr_hits, 1);
    }
}

typedef struct {
    QueueHandle_t q;
    EventGroupHandle_t eg;
    SemaphoreHandle_t sem;
} worker_ctx_t;

static void freertos_worker_task(void *arg)
{
    worker_ctx_t *ctx = (worker_ctx_t *)arg;
    uint32_t val = 0x1234U;
    CHECK(xQueueSend(ctx->q, &val, pdMS_TO_TICKS(100)) == pdTRUE);
    xEventGroupSetBits(ctx->eg, BIT0 | BIT2);
    CHECK(xSemaphoreGive(ctx->sem) == pdTRUE);
}

static void test_esp_heap_and_version(void)
{
    CHECK(ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 3, 0));
    CHECK(esp_get_idf_version() != NULL);

    uint8_t *psram_dma_buf = (uint8_t *)heap_caps_malloc(
        1024U, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    CHECK(psram_dma_buf != NULL);
    CHECK(((uintptr_t)psram_dma_buf % BK_FRAME_QUEUE_ALIGN_BYTES) == 0U);
    memset(psram_dma_buf, 0x5A, 1024U);

    uint8_t *grown = (uint8_t *)heap_caps_realloc(psram_dma_buf, 2048U, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    CHECK(grown != NULL);
    CHECK(((uintptr_t)grown % BK_FRAME_QUEUE_ALIGN_BYTES) == 0U);
    CHECK(grown[0] == 0x5A && grown[1023] == 0x5A);
    heap_caps_free(grown);

    void *pref = heap_caps_calloc_prefer(16U, 4U, 2U, MALLOC_CAP_SPIRAM, MALLOC_CAP_INTERNAL);
    CHECK(pref != NULL);
    heap_caps_free(pref);

    void *al = heap_caps_aligned_alloc(64U, 128U, MALLOC_CAP_DEFAULT);
    CHECK(al != NULL);
    CHECK(((uintptr_t)al % 64U) == 0U);
    heap_caps_aligned_free(al);

    CHECK(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) > 0U);
    CHECK(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) > 0U);
}

static void test_esp_timer_step_and_auto(void)
{
    /* 1) Deterministic manual step mode */
    bk_esp_timer_set_auto_dispatch(false);
    int ticks = 0;
    esp_timer_create_args_t targs = {
        .callback = step_timer_cb,
        .arg = &ticks,
        .name = "periodic_step",
    };
    esp_timer_handle_t th = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&targs, &th));
    ESP_ERROR_CHECK(esp_timer_start_periodic(th, 10000ULL));
    CHECK(esp_timer_is_active(th));

    uint64_t t0 = (uint64_t)esp_timer_get_time();
    bk_esp_timer_step_us(th, t0 + 35000ULL);
    CHECK(ticks >= 3);

    ESP_ERROR_CHECK(esp_timer_restart(th, 20000ULL));
    ESP_ERROR_CHECK(esp_timer_stop(th));
    ESP_ERROR_CHECK(esp_timer_delete(th));

    /* 2) Real automatic background thread dispatch */
    bk_esp_timer_set_auto_dispatch(true);
    atomic_store(&g_auto_once_hits, 0);
    atomic_store(&g_auto_periodic_hits, 0);

    esp_timer_handle_t t_once = NULL;
    esp_timer_handle_t t_per = NULL;
    esp_timer_create_args_t once_args = {
        .callback = auto_once_cb,
        .name = "auto_once",
    };
    esp_timer_create_args_t per_args = {
        .callback = auto_periodic_cb,
        .name = "auto_periodic",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&once_args, &t_once));
    ESP_ERROR_CHECK(esp_timer_create(&per_args, &t_per));
    ESP_ERROR_CHECK(esp_timer_start_once(t_once, 15000ULL));
    ESP_ERROR_CHECK(esp_timer_start_periodic(t_per, 10000ULL));

    vTaskDelay(pdMS_TO_TICKS(70));
    CHECK(atomic_load(&g_auto_once_hits) == 1);
    CHECK(atomic_load(&g_auto_periodic_hits) >= 3);
    CHECK(!esp_timer_is_active(t_once));

    ESP_ERROR_CHECK(esp_timer_stop(t_per));
    ESP_ERROR_CHECK(esp_timer_delete(t_per));
    ESP_ERROR_CHECK(esp_timer_delete(t_once));
}

static void test_esp_freertos_primitives(void)
{
    portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&mux);
    portEXIT_CRITICAL(&mux);

    SemaphoreHandle_t mtx = xSemaphoreCreateRecursiveMutex();
    CHECK(mtx != NULL);
    CHECK(xSemaphoreTakeRecursive(mtx, pdMS_TO_TICKS(50)) == pdTRUE);
    CHECK(xSemaphoreTakeRecursive(mtx, pdMS_TO_TICKS(50)) == pdTRUE);
    CHECK(xSemaphoreGiveRecursive(mtx) == pdTRUE);
    CHECK(xSemaphoreGiveRecursive(mtx) == pdTRUE);
    vSemaphoreDelete(mtx);

    QueueHandle_t q = xQueueCreate(4U, sizeof(uint32_t));
    EventGroupHandle_t eg = xEventGroupCreate();
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    CHECK(q != NULL && eg != NULL && sem != NULL);

    worker_ctx_t ctx = { .q = q, .eg = eg, .sem = sem };
    TaskHandle_t task = NULL;
    CHECK(xTaskCreate(freertos_worker_task, "frtos_w", 4096U, &ctx, 5U, &task) == pdPASS);

    CHECK(xSemaphoreTake(sem, pdMS_TO_TICKS(200)) == pdTRUE);
    EventBits_t bits = xEventGroupWaitBits(eg, BIT0 | BIT2, pdTRUE, pdTRUE, pdMS_TO_TICKS(200));
    CHECK((bits & (BIT0 | BIT2)) == (BIT0 | BIT2));
    CHECK(xEventGroupGetBits(eg) == 0U);

    uint32_t out = 0U;
    CHECK(xQueuePeek(q, &out, 0U) == pdTRUE);
    CHECK(out == 0x1234U);
    CHECK(uxQueueMessagesWaiting(q) == 1U);
    out = 0U;
    CHECK(xQueueReceive(q, &out, pdMS_TO_TICKS(50)) == pdTRUE);
    CHECK(out == 0x1234U);

    vTaskDelete(task);
    vSemaphoreDelete(sem);
    vEventGroupDelete(eg);
    vQueueDelete(q);

    /* FreeRTOS software timer */
    int timer_id = 77;
    atomic_store(&g_rtos_timer_hits, 0);
    TimerHandle_t rt = xTimerCreate("rt_test", pdMS_TO_TICKS(10), pdTRUE, &timer_id, rtos_timer_cb);
    CHECK(rt != NULL);
    CHECK(xTimerStart(rt, 0U) == pdPASS);
    CHECK(xTimerIsTimerActive(rt) == pdTRUE);
    vTaskDelay(pdMS_TO_TICKS(45));
    CHECK(atomic_load(&g_rtos_timer_hits) >= 2);
    CHECK(xTimerStop(rt, 0U) == pdPASS);
    CHECK(xTimerDelete(rt, 0U) == pdPASS);
}

static void test_esp_nvs_and_event_loop(void)
{
    /* Auto-init NVS without manual bk_esp_nvs_bind_storage */
    ESP_ERROR_CHECK(nvs_flash_init());
    nvs_handle_t nvs = NULL;
    ESP_ERROR_CHECK(nvs_open("sys_cfg", NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_i8(nvs, "k_i8", -42));
    ESP_ERROR_CHECK(nvs_set_u16(nvs, "k_u16", 65000U));
    ESP_ERROR_CHECK(nvs_set_u32(nvs, "boot_cnt", 17U));
    ESP_ERROR_CHECK(nvs_set_i64(nvs, "k_i64", -9876543210LL));
    ESP_ERROR_CHECK(nvs_set_str(nvs, "board", "bk7259_robot"));
    ESP_ERROR_CHECK(nvs_commit(nvs));

    int8_t v_i8 = 0;
    uint16_t v_u16 = 0;
    uint32_t boot_cnt = 0U;
    int64_t v_i64 = 0;
    ESP_ERROR_CHECK(nvs_get_i8(nvs, "k_i8", &v_i8));
    ESP_ERROR_CHECK(nvs_get_u16(nvs, "k_u16", &v_u16));
    ESP_ERROR_CHECK(nvs_get_u32(nvs, "boot_cnt", &boot_cnt));
    ESP_ERROR_CHECK(nvs_get_i64(nvs, "k_i64", &v_i64));
    CHECK(v_i8 == -42 && v_u16 == 65000U && boot_cnt == 17U && v_i64 == -9876543210LL);

    size_t queried_len = 0U;
    ESP_ERROR_CHECK(nvs_get_str(nvs, "board", NULL, &queried_len));
    CHECK(queried_len == strlen("bk7259_robot") + 1U);
    CHECK(nvs_get_blob(nvs, "no_such_key", NULL, &queried_len) == ESP_ERR_NVS_NOT_FOUND);

    char board_name[32] = {0};
    size_t blen = sizeof(board_name);
    ESP_ERROR_CHECK(nvs_get_str(nvs, "board", board_name, &blen));
    CHECK(strcmp(board_name, "bk7259_robot") == 0);

    /* NVS entry iterator */
    nvs_iterator_t it = NULL;
    esp_err_t it_err = nvs_entry_find(NVS_DEFAULT_PART_NAME, "sys_cfg", NVS_TYPE_ANY, &it);
    int entry_count = 0;
    while (it_err == ESP_OK) {
        nvs_entry_info_t info;
        ESP_ERROR_CHECK(nvs_entry_info(it, &info));
        CHECK(strcmp(info.namespace_name, "sys_cfg") == 0);
        entry_count++;
        it_err = nvs_entry_next(&it);
    }
    CHECK(entry_count == 5);
    nvs_release_iterator(it);

    nvs_close(nvs);
    ESP_ERROR_CHECK(nvs_flash_deinit());

    /* Default event loop + instance register/unregister */
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    int def_sum = 0;
    esp_event_handler_instance_t inst = NULL;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        TEST_DEFAULT_EVENTS, 7, on_esp_evt_rx, &def_sum, &inst));
    uint32_t v1 = 100U;
    ESP_ERROR_CHECK(esp_event_post(TEST_DEFAULT_EVENTS, 7, &v1, sizeof(v1), 50U));
    CHECK(def_sum == 100);
    ESP_ERROR_CHECK(esp_event_handler_instance_unregister(TEST_DEFAULT_EVENTS, 7, inst));
    ESP_ERROR_CHECK(esp_event_post(TEST_DEFAULT_EVENTS, 7, &v1, sizeof(v1), 50U));
    CHECK(def_sum == 100);
    ESP_ERROR_CHECK(esp_event_loop_delete_default());

    /* Custom event loop */
    esp_event_loop_args_t largs = {
        .queue_size = 8,
        .task_name = "test_esp_evt",
        .task_stack_size = 4096,
    };
    esp_event_loop_handle_t loop = NULL;
    ESP_ERROR_CHECK(esp_event_loop_create(&largs, &loop));
    int rx_val = 0;
    ESP_ERROR_CHECK(esp_event_handler_register_with(
        loop, TEST_APP_EVENTS, 42, on_esp_evt_rx, &rx_val));
    uint32_t payload = 2026U;
    ESP_ERROR_CHECK(esp_event_post_to(
        loop, TEST_APP_EVENTS, 42, &payload, sizeof(payload), 100U));
    CHECK(rx_val == 2026);
    ESP_ERROR_CHECK(esp_event_loop_delete(loop));
}

static void test_esp_gpio_and_led_indicator_v2(void)
{
    bk_esp_gpio_reset_mocks();
    gpio_config_t gcfg = {
        .pin_bit_mask = (1ULL << GPIO_NUM_12),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&gcfg));
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_12, 1));
    CHECK(gpio_get_level(GPIO_NUM_12) == 1);

    int pin_arg = GPIO_NUM_12;
    atomic_store(&g_gpio_isr_hits, 0);
    ESP_ERROR_CHECK(gpio_install_isr_service(ESP_INTR_FLAG_IRAM));
    ESP_ERROR_CHECK(gpio_isr_handler_add(GPIO_NUM_12, mock_gpio_isr, &pin_arg));
    ESP_ERROR_CHECK(gpio_intr_enable(GPIO_NUM_12));
    ESP_ERROR_CHECK(bk_esp_gpio_trigger_mock_isr(GPIO_NUM_12));
    CHECK(atomic_load(&g_gpio_isr_hits) == 1);
    ESP_ERROR_CHECK(gpio_isr_handler_remove(GPIO_NUM_12));
    gpio_uninstall_isr_service();

    /* Espressif led_indicator v2.x 2-argument API */
    led_indicator_config_t lcfg = {
        .blink_lists = NULL,
        .blink_list_num = BLINK_MAX,
    };
    led_indicator_gpio_config_t lgpio = {
        .is_active_level_high = true,
        .gpio_num = GPIO_NUM_12,
    };
    led_indicator_handle_t led = NULL;
    ESP_ERROR_CHECK(led_indicator_new_gpio_device(&lcfg, &lgpio, &led));
    CHECK(led != NULL);
    ESP_ERROR_CHECK(led_indicator_start(led, BLINK_BREATHE));
    CHECK(bk_led_indicator_get_active_pattern(led) == BK_LED_PATTERN_BREATHE);
    ESP_ERROR_CHECK(led_indicator_start(led, BLINK_FAST));
    CHECK(bk_led_indicator_get_active_pattern(led) == BK_LED_PATTERN_FAST_BLINK);
    ESP_ERROR_CHECK(led_indicator_stop(led, BLINK_FAST));
    CHECK(bk_led_indicator_get_active_pattern(led) == BK_LED_PATTERN_BREATHE);
    ESP_ERROR_CHECK(led_indicator_set_brightness(led, 180U));
    CHECK(led_indicator_get_brightness(led) == 180U);
    ESP_ERROR_CHECK(led_indicator_delete(led));
}

int main(void)
{
    bk_port_reset_mem_stats();
    test_esp_heap_and_version();
    test_esp_timer_step_and_auto();
    test_esp_freertos_primitives();
    test_esp_nvs_and_event_loop();
    test_esp_gpio_and_led_indicator_v2();

    bk_port_mem_stats_t mstats;
    bk_port_get_mem_stats(&mstats);
    CHECK(mstats.current_allocated_bytes == 0U);
    CHECK(mstats.active_allocations == 0U);

    uint8_t mock_flash[4096] = {0};
    bk_storage_config_t mcfg = {
        .flash_sim_buf = mock_flash,
        .flash_sim_size = sizeof(mock_flash),
    };
    bk_storage_handle_t mstore = NULL;
    CHECK(bk_storage_open(&mcfg, &mstore) == BK_OK);
    bk_esp_nvs_bind_storage(mstore);
    CHECK(mock_esp_comp_ping() == ESP_OK);

    /* Reject 16-char namespace (must be < BK_STORAGE_MAX_NS_LEN) */
    nvs_handle_t bad_ns = NULL;
    CHECK(nvs_open("0123456789abcdef", NVS_READWRITE, &bad_ns) == ESP_ERR_INVALID_ARG);
    nvs_handle_t ok_ns = NULL;
    CHECK(nvs_open("0123456789abcde", NVS_READWRITE, &ok_ns) == ESP_OK);
    CHECK(nvs_set_u32(ok_ns, "k1", 42U) == ESP_OK);
    nvs_close(ok_ns);

    bk_esp_nvs_bind_storage(NULL);
    bk_storage_close(mstore);

    bk_port_get_mem_stats(&mstats);
    CHECK(mstats.current_allocated_bytes == 0U);
    CHECK(mstats.active_allocations == 0U);

    printf("PASS: test_esp_compat (heap_caps, esp_timer auto+step, freertos, nvs+iter, esp_event default+custom, gpio, led_indicator v2)\n");
    return 0;
}
