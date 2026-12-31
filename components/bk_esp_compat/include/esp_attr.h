/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_ATTR_H
#define BK_OPEN_FRAMEWORK_ESP_ATTR_H

#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif

#ifndef RTC_DATA_ATTR
#define RTC_DATA_ATTR
#endif

#ifndef RTC_RODATA_ATTR
#define RTC_RODATA_ATTR
#endif

#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif

#ifndef NOINLINE_ATTR
#define NOINLINE_ATTR __attribute__((noinline))
#endif

#ifndef FORCE_INLINE_ATTR
#define FORCE_INLINE_ATTR static inline __attribute__((always_inline))
#endif

#ifndef FLAG_ATTR
#define FLAG_ATTR(TYPE)
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_ATTR_H */
