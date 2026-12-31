/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_HEAP_CAPS_H
#define BK_OPEN_FRAMEWORK_ESP_HEAP_CAPS_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_caps.h"
#include "bk_port_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MALLOC_CAP_DEFAULT  0U
#define MALLOC_CAP_EXEC     (1U << 0)
#define MALLOC_CAP_32BIT    (1U << 1)
#define MALLOC_CAP_8BIT     (1U << 2)
#define MALLOC_CAP_DMA      (1U << 3)
#define MALLOC_CAP_SPIRAM   (1U << 10)
#define MALLOC_CAP_INTERNAL (1U << 11)
#define MALLOC_CAP_RTCRAM   (1U << 13)
#define MALLOC_CAP_TCM      (1U << 14)

static inline uint32_t bk_esp_map_heap_caps(uint32_t esp_caps)
{
    uint32_t bk_caps = BK_MEM_CAP_DEFAULT;
    if (esp_caps & MALLOC_CAP_SPIRAM) {
        bk_caps |= BK_MEM_CAP_PSRAM_CACHEABLE;
    } else if (esp_caps & MALLOC_CAP_INTERNAL) {
        bk_caps |= BK_MEM_CAP_SRAM;
    }
    if (esp_caps & MALLOC_CAP_DMA) {
        bk_caps |= BK_MEM_CAP_DMA_ALIGN64;
    }
    return bk_caps;
}

void *heap_caps_malloc(size_t size, uint32_t caps);
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps);
void heap_caps_free(void *ptr);

void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);
void *heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps);
void heap_caps_aligned_free(void *ptr);
void *heap_caps_malloc_prefer(size_t size, size_t num, ...);
void *heap_caps_calloc_prefer(size_t n, size_t size, size_t num, ...);
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
size_t heap_caps_get_minimum_free_size(uint32_t caps);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_HEAP_CAPS_H */
