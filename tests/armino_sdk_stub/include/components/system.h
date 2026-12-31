/* SPDX-License-Identifier: Apache-2.0 */
#ifndef ARMINO_STUB_COMPONENTS_SYSTEM_H
#define ARMINO_STUB_COMPONENTS_SYSTEM_H

#include <stdbool.h>
#include <stddef.h>

int bk_rand(void);

/* Exact ABI signatures from bk_avdk_smp/ap/middleware/arch/cortex-m/cache.c */
bool bk_dcache_addr_is_cacheable(const void *addr, size_t len);
void bk_dcache_clean_for_producer(void *addr, size_t size);
void bk_dcache_invalidate_for_consumer(void *addr, size_t size);

#endif /* ARMINO_STUB_COMPONENTS_SYSTEM_H */
