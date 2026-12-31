/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

/* CH390 SPI Command Opcodes */
#define CH390_SPI_RD  0x00
#define CH390_SPI_WR  0x80
#define CH390_SPI_RD_BURST  0x72  /* MRCMD: read RX FIFO burst */
#define CH390_SPI_WR_BURST  0xF8  /* MWCMD: write TX FIFO burst */

/* CH390 Register Addresses */
#define CH390_NCR     0x00  /* Network Control Register */
#define CH390_NSR     0x01  /* Network Status Register */
#define CH390_TCR     0x02  /* TX Control Register */
#define CH390_TSR1    0x03  /* TX Status Register I */
#define CH390_TSR2    0x04  /* TX Status Register II */
#define CH390_RCR     0x05  /* RX Control Register */
#define CH390_RSR     0x06  /* RX Status Register */
#define CH390_ROCR    0x07  /* Receive Overflow Counter Register */
#define CH390_BPTR    0x08  /* Back Pressure Threshold Register */
#define CH390_FCTR    0x09  /* Flow Control Threshold Register */
#define CH390_FCR     0x0A  /* RX Flow Control Register */
#define CH390_EPCR    0x0B  /* EEPROM & PHY Control Register */
#define CH390_EPAR    0x0C  /* EEPROM & PHY Address Register */
#define CH390_EPDRL   0x0D  /* EEPROM & PHY Data Register Low */
#define CH390_EPDRH   0x0E  /* EEPROM & PHY Data Register High */
#define CH390_WCR     0x0F  /* Wake Up Control Register */
#define CH390_PAR     0x10  /* Physical Address Register (MAC) 0x10-0x15 */
#define CH390_MAR     0x16  /* Multicast Address Register 0x16-0x1D */
#define CH390_GPCR    0x1E  /* General Purpose Control Register */
#define CH390_GPR     0x1F  /* General Purpose Register */
#define CH390_TRPAL   0x22  /* TX SRAM Read Pointer Address Low */
#define CH390_TRPAH   0x23  /* TX SRAM Read Pointer Address High */
#define CH390_RWPAL   0x24  /* RX SRAM Write Pointer Address Low */
#define CH390_RWPAH   0x25  /* RX SRAM Write Pointer Address High */
#define CH390_VIDL    0x28  /* Vendor ID Low */
#define CH390_VIDH    0x29  /* Vendor ID High */
#define CH390_PIDL    0x2A  /* Product ID Low */
#define CH390_PIDH    0x2B  /* Product ID High */
#define CH390_CHIPR   0x2C  /* Chip Revision */
#define CH390_TCR2    0x2D  /* TX Control Register 2 */
#define CH390_ATCR    0x30  /* Auto-Transmit Control Register */
#define CH390_TCSCR   0x31  /* Transmit Check Sum Control Register */
#define CH390_RCSCSR  0x32  /* Receive Check Sum Control Status Register */
#define CH390_MPAR    0x33  /* MII PHY Address Register */
#define CH390_SBCR    0x38  /* SPI Bus Control Register */
#define CH390_INTCR   0x39  /* INT Pin Control Register */
#define CH390_PPCSR   0x3D  /* Pause Packet Control Status Register */
#define CH390_EEE_IN  0x3E  /* IEEE 802.3az Enter Counter Register */
#define CH390_EEE_OUT 0x3F  /* IEEE 802.3az Leave Counter Register */
#define CH390_ALNCR   0x4A  /* SPI Byte Align Error Counter Register */
#define CH390_RLENCR  0x52  /* RX Data Packet Length Control Register */
#define CH390_BCASTCR 0x53  /* RX Broadcast Control Register */
#define CH390_INTCKCR 0x54  /* INT Pin Clock Output Control Register */
#define CH390_MRCMDX  0x70  /* Memory Data Pre-Fetch Read Command Without Addr Inc */
#define CH390_MRCMDX1 0x71  /* Memory Data Read Command Without Addr Inc */
#define CH390_MRCMD   0x72  /* Memory Data Read Command With Addr Inc */
#define CH390_MRRL    0x74  /* Memory Data Read Address Register Low */
#define CH390_MRRH    0x75  /* Memory Data Read Address Register High */
#define CH390_MWCMDX  0x76  /* Memory Data Write Command Without Addr Inc */
#define CH390_MWCMD   0x78  /* Memory Data Write Command With Addr Inc */
#define CH390_MWRL    0x7A  /* Memory Data Write Address Register Low */
#define CH390_MWRH    0x7B  /* Memory Data Write Address Register High */
#define CH390_TXPLL   0x7C  /* TX Packet Length Low */
#define CH390_TXPLH   0x7D  /* TX Packet Length High */
#define CH390_ISR     0x7E  /* Interrupt Status Register */
#define CH390_IMR     0x7F  /* Interrupt Mask Register */

/* NCR bits */
#define NCR_RST       (1 << 0)  /* Software Reset */
#define NCR_LBK_MASK  (3 << 1)  /* Loopback mode */
#define NCR_FDX       (1 << 3)  /* Full-Duplex mode (read-only in AN mode) */
#define NCR_WAKEEN    (1 << 6)  /* Wake-up Enable */

/* WCR values */
#define WCR_WAKEUP_DISABLE 0x00U

/* NSR bits */
#define NSR_RXOV      (1 << 1)  /* RX FIFO Overflow */
#define NSR_TX1END    (1 << 2)  /* TX Packet 1 Complete */
#define NSR_TX2END    (1 << 3)  /* TX Packet 2 Complete */
#define NSR_WAKEST    (1 << 5)  /* Wake-up Event Status */
#define NSR_LINKST    (1 << 6)  /* Link Status */
#define NSR_SPEED     (1 << 7)  /* Speed: 0=100M, 1=10M */

#define NSR_CLEAR_WAKEUP_TX 0x2CU  /* Init: clear wake-up and TX completion flags */

/* TCR bits */
#define TCR_TXREQ     (1 << 0)  /* TX Request */
#define TCR_CRC_DIS   (1 << 1)  /* Disable CRC append */
#define TCR_PAD_DIS   (1 << 2)  /* Disable auto padding */

/* TCR2 values */
#define TCR2_RETRY_LATE_COLLISION 0x40U

/* RCR bits */
#define RCR_RXEN      (1 << 0)  /* RX Enable */
#define RCR_PRMSC     (1 << 1)  /* Promiscuous Mode */
#define RCR_ALL       (1 << 3)  /* Pass All Multicast */
#define RCR_DIS_CRC   (1 << 4)  /* Discard CRC Error Packet */
#define RCR_DIS_LONG  (1 << 5)  /* Discard Long Packet */

/* RSR bits (CH390DS1 5.7) */
#define RSR_FOE       (1 << 0)  /* RX Memory Overflow Error */
#define RSR_CE        (1 << 1)  /* CRC Error */
#define RSR_AE        (1 << 2)  /* Alignment Error */
#define RSR_PLE       (1 << 3)  /* Physical Layer Error */
#define RSR_RWTO      (1 << 4)  /* Receive Watchdog Time-Out (>2048 bytes) */
#define RSR_LCS       (1 << 5)  /* Late Collision Seen */
#define RSR_MF        (1 << 6)  /* Multicast Frame (informational, not an error) */
#define RSR_RF        (1 << 7)  /* Runt Frame (<64 bytes) */

/* ISR/IMR bits */
#define ISR_PR        (1 << 0)  /* Packet Received */
#define ISR_PT        (1 << 1)  /* Packet Transmitted */
#define ISR_ROS       (1 << 2)  /* RX Overflow */
#define ISR_ROO       (1 << 3)  /* RX Overflow Counter Overflow */
#define ISR_UDRUN     (1 << 4)  /* TX Underrun */
#define ISR_LNKCHG    (1 << 5)  /* Link Status Change */
#define ISR_ALL       0x3F

/* IMR default: enable RX and link change */
#define IMR_PAR       (1 << 7)  /* Pointer Auto-Return (must set) */
#define IMR_DEFAULT   (IMR_PAR | ISR_PR | ISR_LNKCHG)

/* TCSCR / RCSCSR values */
#define TCSCR_IP_TCP_UDP_CHECKSUM 0x07U
#define RCSCSR_CHECKSUM_DISABLE   0x00U

/* RLENCR values: enable RX length filter, 24 * 64 = 1536 bytes */
#define RLENCR_RXLEN      (1U << 7)
#define RLENCR_MAXRXLEN(n) (((n) & 0x1FU))
#define RLENCR_LIMIT_1536 (RLENCR_RXLEN | RLENCR_MAXRXLEN(24U))

/* INTCR / INTCKCR values */
#define INTCR_PUSH_PULL_ACTIVE_HIGH 0x00U
#define INTCKCR_CLOCK_OUTPUT_DISABLE 0x00U

/* Chip ID expected value */
#define CH390_CHIP_ID   0x91
