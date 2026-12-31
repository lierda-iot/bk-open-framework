/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_TYPES_H
#define BK_OPEN_FRAMEWORK_ESP_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_bit_defs.h"

#ifndef __containerof
#define __containerof(ptr, type, member)                                       \
    ({                                                                         \
        const typeof(((type *)0)->member) *__mptr = (ptr);                     \
        (type *)((char *)__mptr - offsetof(type, member));                     \
    })
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_TYPES_H */
