/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isolated ESP-IDF/Newlib <sys/queue.h> compatibility shim.
 * Chains into the host/toolchain <sys/queue.h> via #include_next and backfills
 * BSD/Newlib *_FOREACH_SAFE macros missing from glibc's legacy <sys/queue.h>
 * on Linux hosts. On macOS (BSD) and Armino (Newlib) these macros are already
 * defined so the guards are a no-op.
 */
#ifndef BK_OPEN_FRAMEWORK_ESP_SYS_QUEUE_H
#define BK_OPEN_FRAMEWORK_ESP_SYS_QUEUE_H

#include_next <sys/queue.h>

#ifndef SLIST_FOREACH_SAFE
#define SLIST_FOREACH_SAFE(var, head, field, tvar)            \
    for ((var) = SLIST_FIRST((head));                         \
         (var) && ((tvar) = SLIST_NEXT((var), field), 1);     \
         (var) = (tvar))
#endif

#ifndef LIST_FOREACH_SAFE
#define LIST_FOREACH_SAFE(var, head, field, tvar)             \
    for ((var) = LIST_FIRST((head));                          \
         (var) && ((tvar) = LIST_NEXT((var), field), 1);      \
         (var) = (tvar))
#endif

#ifndef STAILQ_FOREACH_SAFE
#define STAILQ_FOREACH_SAFE(var, head, field, tvar)           \
    for ((var) = STAILQ_FIRST((head));                        \
         (var) && ((tvar) = STAILQ_NEXT((var), field), 1);    \
         (var) = (tvar))
#endif

#ifndef TAILQ_FOREACH_SAFE
#define TAILQ_FOREACH_SAFE(var, head, field, tvar)            \
    for ((var) = TAILQ_FIRST((head));                         \
         (var) && ((tvar) = TAILQ_NEXT((var), field), 1);     \
         (var) = (tvar))
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_SYS_QUEUE_H */
