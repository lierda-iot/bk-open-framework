/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#define MALLOC_CAP_SPIRAM   (1U << 0)
#define MALLOC_CAP_INTERNAL (1U << 1)
#define MALLOC_CAP_8BIT     (1U << 2)
#define heap_caps_malloc                 cp_heap_caps_malloc
#define heap_caps_calloc                 cp_heap_caps_calloc
#define heap_caps_realloc                cp_heap_caps_realloc
#define heap_caps_free                   cp_heap_caps_free
#define heap_caps_get_free_size          cp_heap_caps_get_free_size
#define heap_caps_get_largest_free_block cp_heap_caps_get_largest_free_block
#define heap_caps_get_total_size         cp_heap_caps_get_total_size
void *cp_heap_caps_malloc(size_t size, uint32_t caps);
void *cp_heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void *cp_heap_caps_realloc(void *ptr, size_t size, uint32_t caps);
void cp_heap_caps_free(void *ptr);
size_t cp_heap_caps_get_free_size(uint32_t caps);
size_t cp_heap_caps_get_largest_free_block(uint32_t caps);
size_t cp_heap_caps_get_total_size(uint32_t caps);
