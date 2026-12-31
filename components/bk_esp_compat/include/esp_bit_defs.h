/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_ESP_BIT_DEFS_H
#define BK_OPEN_FRAMEWORK_ESP_BIT_DEFS_H

#if defined(BEKEN_PLATFORM)
#include <common/bk_include.h>
#endif

#ifndef BIT
#define BIT(nr) (1UL << (nr))
#endif

#ifndef BIT64
#define BIT64(nr) (1ULL << (nr))
#endif

#define BIT0  (0x00000001UL)
#define BIT1  (0x00000002UL)
#define BIT2  (0x00000004UL)
#define BIT3  (0x00000008UL)
#define BIT4  (0x00000010UL)
#define BIT5  (0x00000020UL)
#define BIT6  (0x00000040UL)
#define BIT7  (0x00000080UL)
#define BIT8  (0x00000100UL)
#define BIT9  (0x00000200UL)
#define BIT10 (0x00000400UL)
#define BIT11 (0x00000800UL)
#define BIT12 (0x00001000UL)
#define BIT13 (0x00002000UL)
#define BIT14 (0x00004000UL)
#define BIT15 (0x00008000UL)
#define BIT16 (0x00010000UL)
#define BIT17 (0x00020000UL)
#define BIT18 (0x00040000UL)
#define BIT19 (0x00080000UL)
#define BIT20 (0x00100000UL)
#define BIT21 (0x00200000UL)
#define BIT22 (0x00400000UL)
#define BIT23 (0x00800000UL)
#define BIT24 (0x01000000UL)
#define BIT25 (0x02000000UL)
#define BIT26 (0x04000000UL)
#define BIT27 (0x08000000UL)
#define BIT28 (0x10000000UL)
#define BIT29 (0x20000000UL)
#define BIT30 (0x40000000UL)
#define BIT31 (0x80000000UL)

#endif /* BK_OPEN_FRAMEWORK_ESP_BIT_DEFS_H */
