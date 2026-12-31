/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_ERR_H
#define BK_OPEN_FRAMEWORK_ESP_ERR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "bk_err.h"

#ifndef __containerof
#define __containerof(ptr, type, member)                                       \
    ({                                                                         \
        const typeof(((type *)0)->member) *__mptr = (ptr);                     \
        (type *)((char *)__mptr - offsetof(type, member));                     \
    })
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef bk_of_err_t esp_err_t;

#define ESP_OK                      BK_OK
#define ESP_FAIL                    (-1)
#define ESP_ERR_NO_MEM              BK_ERR_NO_MEM
#define ESP_ERR_INVALID_ARG         BK_ERR_INVALID_ARG
#define ESP_ERR_INVALID_STATE       BK_ERR_INVALID_STATE
#define ESP_ERR_INVALID_SIZE        BK_ERR_PAYLOAD_TOO_LARGE
#define ESP_ERR_NOT_FOUND           BK_ERR_NOT_FOUND
#define ESP_ERR_NOT_SUPPORTED       BK_ERR_NOT_SUPPORTED
#define ESP_ERR_TIMEOUT             BK_ERR_TIMEOUT
#define ESP_ERR_INVALID_CRC         BK_ERR_CRC_MISMATCH

/* Additional standard ESP-IDF v5 error codes */
#define ESP_ERR_INVALID_RESPONSE    (0x108)
#define ESP_ERR_INVALID_VERSION     (0x10A)
#define ESP_ERR_INVALID_MAC         (0x10B)
#define ESP_ERR_NOT_FINISHED        (0x10C)
#define ESP_ERR_NOT_ALLOWED         (0x10D)

/* Standard ESP-IDF NVS error codes */
#define ESP_ERR_NVS_BASE            (0x1100)
#define ESP_ERR_NVS_NOT_INITIALIZED (ESP_ERR_NVS_BASE + 0x01)
#define ESP_ERR_NVS_NOT_FOUND       BK_ERR_NOT_FOUND
#define ESP_ERR_NVS_TYPE_MISMATCH   (ESP_ERR_NVS_BASE + 0x03)
#define ESP_ERR_NVS_READ_ONLY       (ESP_ERR_NVS_BASE + 0x04)
#define ESP_ERR_NVS_NOT_ENOUGH_SPACE (ESP_ERR_NVS_BASE + 0x05)
#define ESP_ERR_NVS_INVALID_NAME    (ESP_ERR_NVS_BASE + 0x06)
#define ESP_ERR_NVS_INVALID_HANDLE  (ESP_ERR_NVS_BASE + 0x07)
#define ESP_ERR_NVS_REMOVE_FAILED   (ESP_ERR_NVS_BASE + 0x08)
#define ESP_ERR_NVS_KEY_TOO_LONG    (ESP_ERR_NVS_BASE + 0x09)
#define ESP_ERR_NVS_INVALID_LENGTH  (ESP_ERR_NVS_BASE + 0x0C)
#define ESP_ERR_NVS_NO_FREE_PAGES   (ESP_ERR_NVS_BASE + 0x0D)
#define ESP_ERR_NVS_VALUE_TOO_LONG  (ESP_ERR_NVS_BASE + 0x0E)
#define ESP_ERR_NVS_PART_NOT_FOUND  (ESP_ERR_NVS_BASE + 0x0F)
#define ESP_ERR_NVS_NEW_VERSION_FOUND (ESP_ERR_NVS_BASE + 0x10)

static inline const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_FAIL:                    return "ESP_FAIL";
    case ESP_ERR_INVALID_RESPONSE:    return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_INVALID_VERSION:     return "ESP_ERR_INVALID_VERSION";
    case ESP_ERR_INVALID_MAC:         return "ESP_ERR_INVALID_MAC";
    case ESP_ERR_NOT_FINISHED:        return "ESP_ERR_NOT_FINISHED";
    case ESP_ERR_NOT_ALLOWED:         return "ESP_ERR_NOT_ALLOWED";
    case ESP_ERR_NVS_NOT_INITIALIZED: return "ESP_ERR_NVS_NOT_INITIALIZED";
    case ESP_ERR_NVS_TYPE_MISMATCH:   return "ESP_ERR_NVS_TYPE_MISMATCH";
    case ESP_ERR_NVS_READ_ONLY:       return "ESP_ERR_NVS_READ_ONLY";
    case ESP_ERR_NVS_NOT_ENOUGH_SPACE:return "ESP_ERR_NVS_NOT_ENOUGH_SPACE";
    case ESP_ERR_NVS_INVALID_NAME:    return "ESP_ERR_NVS_INVALID_NAME";
    case ESP_ERR_NVS_INVALID_HANDLE:  return "ESP_ERR_NVS_INVALID_HANDLE";
    case ESP_ERR_NVS_KEY_TOO_LONG:    return "ESP_ERR_NVS_KEY_TOO_LONG";
    case ESP_ERR_NVS_INVALID_LENGTH:  return "ESP_ERR_NVS_INVALID_LENGTH";
    case ESP_ERR_NVS_NO_FREE_PAGES:   return "ESP_ERR_NVS_NO_FREE_PAGES";
    case ESP_ERR_NVS_VALUE_TOO_LONG:  return "ESP_ERR_NVS_VALUE_TOO_LONG";
    case ESP_ERR_NVS_PART_NOT_FOUND:  return "ESP_ERR_NVS_PART_NOT_FOUND";
    case ESP_ERR_NVS_NEW_VERSION_FOUND: return "ESP_ERR_NVS_NEW_VERSION_FOUND";
    default:                          return bk_of_err_to_name(code);
    }
}

#ifndef ESP_ERROR_CHECK
#define ESP_ERROR_CHECK(x)                                                     \
    do {                                                                       \
        esp_err_t __err_rc = (x);                                              \
        if (__err_rc != ESP_OK) {                                              \
            fprintf(stderr, "ESP_ERROR_CHECK failed: %s (%s:%d) err=%d\n", #x, \
                    __FILE__, __LINE__, (int)__err_rc);                        \
            abort();                                                           \
        }                                                                      \
    } while (0)
#endif

#ifndef ESP_ERROR_CHECK_WITHOUT_ABORT
#define ESP_ERROR_CHECK_WITHOUT_ABORT(x)                                       \
    ({                                                                         \
        esp_err_t __err_rc = (x);                                              \
        if (__err_rc != ESP_OK) {                                              \
            fprintf(stderr, "ESP_ERROR_CHECK_WITHOUT_ABORT: %s (%s:%d) err=%d\n", \
                    #x, __FILE__, __LINE__, (int)__err_rc);                    \
        }                                                                      \
        __err_rc;                                                              \
    })
#endif

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_ERR_H */
