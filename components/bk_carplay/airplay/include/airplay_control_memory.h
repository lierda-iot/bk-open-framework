/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stddef.h>
#include <stdlib.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"

static inline void *airplay_control_calloc(size_t count, size_t size)
{
    void *memory = heap_caps_calloc(count, size,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory != NULL) return memory;
    return heap_caps_calloc(count, size,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static inline void airplay_control_free(void *ptr)
{
    heap_caps_free(ptr);
}
#else
static inline void *airplay_control_calloc(size_t count, size_t size)
{
    return calloc(count, size);
}

static inline void airplay_control_free(void *ptr)
{
    free(ptr);
}
#endif
