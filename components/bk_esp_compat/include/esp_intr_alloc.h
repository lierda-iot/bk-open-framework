/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_INTR_ALLOC_H
#define BK_OPEN_FRAMEWORK_ESP_INTR_ALLOC_H

#ifndef ESP_INTR_FLAG_LEVEL1
#define ESP_INTR_FLAG_LEVEL1        (1 << 1)
#endif
#ifndef ESP_INTR_FLAG_LEVEL2
#define ESP_INTR_FLAG_LEVEL2        (1 << 2)
#endif
#ifndef ESP_INTR_FLAG_LEVEL3
#define ESP_INTR_FLAG_LEVEL3        (1 << 3)
#endif
#ifndef ESP_INTR_FLAG_LEVEL4
#define ESP_INTR_FLAG_LEVEL4        (1 << 4)
#endif
#ifndef ESP_INTR_FLAG_LEVEL5
#define ESP_INTR_FLAG_LEVEL5        (1 << 5)
#endif
#ifndef ESP_INTR_FLAG_LEVEL6
#define ESP_INTR_FLAG_LEVEL6        (1 << 6)
#endif
#ifndef ESP_INTR_FLAG_NMI
#define ESP_INTR_FLAG_NMI           (1 << 7)
#endif
#ifndef ESP_INTR_FLAG_SHARED
#define ESP_INTR_FLAG_SHARED        (1 << 8)
#endif
#ifndef ESP_INTR_FLAG_EDGE
#define ESP_INTR_FLAG_EDGE          (1 << 9)
#endif
#ifndef ESP_INTR_FLAG_IRAM
#define ESP_INTR_FLAG_IRAM          (1 << 10)
#endif
#ifndef ESP_INTR_FLAG_INTRDISABLED
#define ESP_INTR_FLAG_INTRDISABLED  (1 << 11)
#endif
#ifndef ESP_INTR_FLAG_LOWMED
#define ESP_INTR_FLAG_LOWMED        (ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_LEVEL2 | ESP_INTR_FLAG_LEVEL3)
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_INTR_ALLOC_H */
