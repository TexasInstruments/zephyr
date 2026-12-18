/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * CC1354P10_1 Sub-1 GHz IEEE 802.15.4 RF configuration interface.
 *
 * The RF command values/overrides are based on the TI CC1354P10_1
 * rfPacketTx example and the TI OpenThread Sub-GHz IEEE port (OT-TI).
 */
#ifndef ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_SUBGHZ_IEEE_H_
#define ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_SUBGHZ_IEEE_H_

#include <stdint.h>

#include <ti/devices/DeviceFamily.h>
/* clang-format off */
#include DeviceFamily_constructPath(driverlib/rf_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_common_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_ieee_cmd.h)
/* clang-format on */
#include <ti/drivers/rf/RF.h>

/*
 * IEEE 802.15.4 Sub-1 GHz page/channel plan used by the TI OpenThread port:
 *   channel 1..10 -> 906..924 MHz, 2 MHz spacing.
 *
 * CMD_IEEE_RX.channel is deliberately kept at 0 for this PHY.  The actual
 * frequency is programmed with CMD_FS before CMD_IEEE_RX/CMD_IEEE_TX.
 */
#define CC13X4_SUBGHZ_CHANNEL_MIN             1U
#define CC13X4_SUBGHZ_CHANNEL_MAX             10U
#define CC13X4_SUBGHZ_DEFAULT_CHANNEL         1U
#define CC13X4_SUBGHZ_CHANNEL_TO_FREQ_MHZ(ch) (906U + ((uint16_t)(ch) - 1U) * 2U)

/* TI CC1354P10_1 generated Sub-1 GHz PA tables. */
#define CC13X4_SUBGHZ_TXPOWERTABLE_868_PA13_SIZE 34
#define CC13X4_SUBGHZ_TXPOWERTABLE_868_PA20_SIZE 8

extern RF_TxPowerTable_Entry
	txPowerTable_cc13x4_subghz_868_pa13[CC13X4_SUBGHZ_TXPOWERTABLE_868_PA13_SIZE];
extern RF_TxPowerTable_Entry
	txPowerTable_cc13x4_subghz_868_pa20[CC13X4_SUBGHZ_TXPOWERTABLE_868_PA20_SIZE];

/* Use the characterized default Sub-1 GHz table for normal operation. */
#define txPowerTable_cc13x4_subghz_ieee txPowerTable_cc13x4_subghz_868_pa13

extern RF_Mode RF_prop_cc13x4_subghz_ieee;
extern rfc_CMD_RADIO_SETUP_PA_t RF_cmdRadioSetup_cc13x4_subghz_ieee;
extern rfc_CMD_FS_t RF_cmdFs_cc13x4_subghz_ieee;
extern rfc_CMD_IEEE_TX_t RF_cmdIeeeTx_cc13x4_subghz_ieee;
extern rfc_CMD_IEEE_RX_t RF_cmdIeeeRx_cc13x4_subghz_ieee;
extern rfc_CMD_IEEE_CSMA_t RF_cmdIeeeCsma_cc13x4_subghz_ieee;
extern rfc_CMD_IEEE_RX_ACK_t RF_cmdIeeeRxAck_cc13x4_subghz_ieee;
extern rfc_CMD_IEEE_ED_SCAN_t RF_cmdIeeeEdScan_cc13x4_subghz_ieee;
extern uint32_t pOverrides_cc13x4_subghz_ieee[];
extern uint32_t pOverridesTxStd_cc13x4_subghz_ieee[];
extern uint32_t pOverridesTx20_cc13x4_subghz_ieee[];

#endif /* ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_SUBGHZ_IEEE_H_ */
