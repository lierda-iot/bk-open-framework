/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_port_cache.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include "../../../tests/host_check.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    bk_port_sem_t sem;
    uint32_t delay_ms;
} sem_giver_ctx_t;

static void sem_giver_thread(void *arg)
{
    sem_giver_ctx_t *ctx = (sem_giver_ctx_t *)arg;
    bk_port_sleep_ms(ctx->delay_ms);
    CHECK(bk_port_sem_give(ctx->sem) == BK_OK);
}

static void test_semaphores(void)
{
    bk_port_sem_t sem = NULL;
    CHECK(bk_port_sem_create(0U, 0U, &sem) == BK_ERR_INVALID_ARG);
    CHECK(bk_port_sem_create(UINT32_MAX, 0U, &sem) == BK_ERR_INVALID_ARG);
    CHECK(bk_port_sem_create(2U, 3U, &sem) == BK_ERR_INVALID_ARG);
    CHECK(bk_port_sem_create(2U, 1U, &sem) == BK_OK);

    /* Initial token succeeds immediately; second non-blocking take times out */
    CHECK(bk_port_sem_take(sem, 0U) == BK_OK);
    CHECK(bk_port_sem_take(sem, 0U) == BK_ERR_TIMEOUT);

    /* Bounded timeout waits and returns BK_ERR_TIMEOUT */
    uint64_t t0 = bk_port_get_time_ms();
    CHECK(bk_port_sem_take(sem, 25U) == BK_ERR_TIMEOUT);
    uint64_t dt = bk_port_get_time_ms() - t0;
    CHECK(dt >= 15U && dt < 500U);

    /* Cross-thread give wakes waiting consumer promptly */
    sem_giver_ctx_t gctx = {.sem = sem, .delay_ms = 20U};
    bk_port_thread_t th = NULL;
    CHECK(bk_port_thread_create("sem_give", 4096U, sem_giver_thread, &gctx, &th) == BK_OK);
    CHECK(bk_port_sem_take(sem, 500U) == BK_OK);
    CHECK(bk_port_thread_join(th) == BK_OK);

    /* Max count clamping: 5 gives on max_count=2 yields 2 takes */
    for (int i = 0; i < 5; ++i) {
        CHECK(bk_port_sem_give(sem) == BK_OK);
    }
    CHECK(bk_port_sem_take(sem, 0U) == BK_OK);
    CHECK(bk_port_sem_take(sem, 0U) == BK_OK);
    CHECK(bk_port_sem_take(sem, 0U) == BK_ERR_TIMEOUT);

    bk_port_sem_destroy(sem);
}

static void test_mem_bounds_and_alignment(void)
{
    bk_port_reset_mem_stats();

    CHECK(bk_port_malloc(0U, BK_MEM_CAP_DEFAULT, "zero") == NULL);
    CHECK(bk_port_malloc(SIZE_MAX, BK_MEM_CAP_DEFAULT, "ovf") == NULL);
    CHECK(bk_port_malloc(SIZE_MAX - 16U, BK_MEM_CAP_DMA_ALIGN64, "ovf_dma") == NULL);
    CHECK(bk_port_calloc(SIZE_MAX, 2U, BK_MEM_CAP_DEFAULT, "ovf_calloc") == NULL);

    void *p_def = bk_port_malloc(37U, BK_MEM_CAP_DEFAULT, "def");
    CHECK(p_def != NULL);
    CHECK(((uintptr_t)p_def % 8U) == 0U);
    bk_port_free(p_def);

    void *p_dma = bk_port_calloc(1U, 73U, BK_MEM_CAP_DMA_ALIGN64 | BK_MEM_CAP_PSRAM_CACHEABLE, "dma");
    CHECK(p_dma != NULL);
    CHECK(((uintptr_t)p_dma % BK_FRAME_QUEUE_ALIGN_BYTES) == 0U);
    bk_port_free(p_dma);

    bk_port_mem_stats_t st;
    bk_port_get_mem_stats(&st);
    CHECK(st.current_allocated_bytes == 0U);
    CHECK(st.active_allocations == 0U);
}

static void test_time_and_random(void)
{
    uint64_t t0 = bk_port_get_time_ms();
    bk_port_sleep_ms(15U);
    uint64_t t1 = bk_port_get_time_ms();
    CHECK(t1 >= t0 + 10U);

    uint8_t r1[16] = {0};
    uint8_t r2[16] = {0};
    CHECK(bk_port_get_random(NULL, 0U) == BK_OK);
    CHECK(bk_port_get_random(NULL, 4U) == BK_ERR_INVALID_ARG);
    CHECK(bk_port_get_random(r1, sizeof(r1)) == BK_OK);
    CHECK(bk_port_get_random(r2, sizeof(r2)) == BK_OK);
    CHECK(memcmp(r1, r2, sizeof(r1)) != 0);
}

int main(void)
{
    test_semaphores();
    test_mem_bounds_and_alignment();
    test_time_and_random();
    printf("PASS: test_bk_port (semaphores, alignment/overflow, monotonic time, random)\n");
    return 0;
}
