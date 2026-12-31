/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BOARD_BK7239N_WF29_PINS_H
#define BK_OPEN_FRAMEWORK_BOARD_BK7239N_WF29_PINS_H

#define BOARD_LED1_GPIO                       15
#define BOARD_LED1_ACTIVE_LOW                 1
#define BOARD_LED2_GPIO                       (-1)
/*
 * DK01 KEY button: module PIN4 / chip P1 / GPIO1, active low (pressed to GND).
 * No external pull-up is populated on DK01, so enable the internal pull-up when used.
 * GPIO1 is shared with UART1 RX (BOARD_UART1_RX_GPIO); do not use both at once.
 */
#define BOARD_KEY1_GPIO                       1

/* DK01 wiring. The SDK mux table controls the actual routing. */
#define BOARD_UART0_ID                        0
#define BOARD_UART0_TX_GPIO                   11
#define BOARD_UART0_RX_GPIO                   10
#define BOARD_UART1_ID                        1
#define BOARD_UART1_TX_GPIO                   0
#define BOARD_UART1_RX_GPIO                   1
#define BOARD_UART3_ID                        3
#define BOARD_UART3_TX_GPIO                   17
#define BOARD_UART3_RX_GPIO                   18
#define BOARD_UART3_CTS_GPIO                  19
#define BOARD_UART3_RTS_GPIO                  20

/*
 * External CH390D SPI Ethernet (ch390_eth example, SPI0).
 * Header positions refer to the 2x20PIN headers on the bottom view (Type-C at
 * bottom, antenna at top; J2 left, J3 right), counted from the antenna end:
 *   SCK  GPIO14 / P14 / PIN13 = J2 pin 12
 *   CS   GPIO15 / P15 / PIN14 = J2 pin 13
 *   MOSI GPIO16 / P16 / PIN25 = J3 pin 13
 *   MISO GPIO17 / P17 / PIN31 = J3 pin 7
 *   INT  GPIO21 / P21 / PIN28 = J3 pin 10
 *   RST  GPIO22 / P22 / PIN12 = J2 pin 11
 *   3V3  = J2 pin 19 or 20 (VDD); GND = J2 pin 14 or J3 pin 19 or 20
 * GPIO15 is shared with BOARD_LED1_GPIO and GPIO17 with BOARD_UART3_TX_GPIO:
 * do not drive LED1 or enable UART3 while CH390D is wired.
 */
#define BOARD_CH390_SPI_ID                    0
#define BOARD_CH390_SPI_SCK_GPIO              14
#define BOARD_CH390_SPI_CS_GPIO               15
#define BOARD_CH390_SPI_MOSI_GPIO             16
#define BOARD_CH390_SPI_MISO_GPIO             17
#define BOARD_CH390_INT_GPIO                  21
#define BOARD_CH390_RST_GPIO                  22
#define BOARD_CH390_SPI_CLOCK_HZ              40000000U

#endif
