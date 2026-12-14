/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * SETTINGS FOR PHY BASED ON RADIO CONTROL LAYER (HEADER FILE)
 *
 *
 * CODE EXPORT INFORMATION
 * This file is generated
 *
 * Tool name                                 SmartRF Studio 8
 * Tool version                              1.3.2.88
 *
 *
 * WORKSPACE INFORMATION
 *
 * Workspace file                            -
 * Device                                    CC1407P
 *     Package                               QFN32 5x5 RHB
 *     Revision(s)                           A (1.0)
 * SDK                                       SimpleLink CC140x PHY Settings 1.01.00
 * Board                                     BP-EM-CC1407P-SE
 * PHY                                       779 - 930 MHz - Proprietary - 50 kbps, 25 kHz dev,
 *                                           2-GFSK - High performance
 *     State                                 Experimental
 *
 *
 * PHY PROPERTIES
 *
 * Run-time properties:
 *     Frequency                             868.000 MHz
 *     TX output power                       5.0 dBm
 *     Transmitted synchronization word      Dual sync is not enabled
 *     Whitening                             Disabled
 * RF channel:
 *     Center frequency                      868.300 MHz
 *     Symbol rate                           50.00000 kBaud
 *     Deviation                             25.000 kHz
 *     RX filter bandwidth                   84.766 kHz
 *     Modulation                            2-GFSK
 * Start of packet:
 *     Transmit start of packet              Enabled
 *     Preamble count                        4 bytes
 *     Preamble bit pattern                  10101010...
 *     Synchronization word length           32 bits
 *     Synchronization word                  0x930B51DE
 * Start of packet detection - WaveMatch:
 *     Preamble margin                       8
 *     Synchronization word margin           8
 * Packet data:
 *     Encoding                              None
 *         Data rate                         50.00000 kbps
 * Packet format:
 *     Header length                         1 bytes
 *     Packet/payload length                 Variable, 8-bit length field
 *     Length field position in header       Bit 0 (MSBit of first byte)
 *     Maximum payload length in RX          0 bytes
 *     Header byte bit order                 Most significant bit first
 *     Payload byte bit order                Most significant bit first
 * End of packet:
 *     Cyclic redundancy check (CRC) type    16-bit, CC1101 compatible
 *     CRC includes packet header            Enabled
 */

#ifndef RCLSETTINGS_H
#define RCLSETTINGS_H

#include <stdint.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx_protocol.h>

/* PHY features */
#define TRX_PHY_FEATURE_WHITENING_DISABLED          0x0000
#define TRX_PHY_FEATURE_WHITENING_CC1101_COMPATIBLE 0x0001
#define TRX_PHY_FEATURE_TX_SYNC_WORD_A              0x0000
#define TRX_PHY_FEATURE_TX_SYNC_WORD_B              0x0002

/* Configuration: MAIN */
extern const uint32_t LRF_mainRegConfig[];
/* Configuration length: MAIN */
extern const uint32_t LRF_mainRegConfig_byteCount;

/* TRX data structures */
extern const struct ti_cc14xx_tx_power_levels TRX_txPowerLevels;

#endif
