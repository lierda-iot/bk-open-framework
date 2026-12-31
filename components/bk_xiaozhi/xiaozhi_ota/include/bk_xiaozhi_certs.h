/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_XIAOZHI_CERTS_H
#define BK_OPEN_FRAMEWORK_BK_XIAOZHI_CERTS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Return the built-in PEM root CA bundle (DigiCert Global Root CA/G2, ISRG Root X1).
 * @param out_len Optional output pointer receiving the bundle size including NUL terminator.
 * @return Pointer to NUL-terminated PEM bytes stored in a single translation unit.
 */
const uint8_t *bk_xiaozhi_ca_bundle_pem(size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_XIAOZHI_CERTS_H */
