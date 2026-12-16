/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * CC1354P10 2.4 GHz IEEE 802.15.4 (O-QPSK) RF command configuration.
 */
#ifndef ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_IEEE_H_
#define ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_IEEE_H_

#include <stdint.h>

#include <ti/devices/DeviceFamily.h>
/* clang-format off */
#include DeviceFamily_constructPath(driverlib/rf_mailbox.h)
#include DeviceFamily_constructPath(driverlib/rf_common_cmd.h)
#include DeviceFamily_constructPath(driverlib/rf_ieee_cmd.h)
/* clang-format on */
#include <ti/drivers/rf/RF.h>

/* IEEE 802.15.4-2020, 10.1.3.3: channels 11..26 in the 2450 MHz O-QPSK PHY */
#define CC13X4_IEEE_CHANNEL_MIN 11U
#define CC13X4_IEEE_CHANNEL_MAX 26U

/* Standard-PA (max +5 dBm) TX power table of the LP-EM-CC1354P10 2.4 GHz front end */
#define CC13X4_TXPOWERTABLE_SIZE 16

extern RF_TxPowerTable_Entry txPowerTable_cc13x4_cc26x4_ieee[CC13X4_TXPOWERTABLE_SIZE];

extern RF_Mode RF_prop_cc13x4_ieee;
extern rfc_CMD_RADIO_SETUP_PA_t RF_cmdRadioSetup_cc13x4_ieee;
extern rfc_CMD_FS_t RF_cmdFs_cc13x4_ieee;
extern rfc_CMD_IEEE_TX_t RF_cmdIeeeTx_cc13x4_ieee;
extern rfc_CMD_IEEE_RX_t RF_cmdIeeeRx_cc13x4_ieee;
extern rfc_CMD_IEEE_CSMA_t RF_cmdIeeeCsma_cc13x4_ieee;
extern rfc_CMD_IEEE_RX_ACK_t RF_cmdIeeeRxAck_cc13x4_ieee;
extern rfc_CMD_IEEE_ED_SCAN_t RF_cmdIeeeEdScan_cc13x4_ieee;

#endif /* ZEPHYR_DRIVERS_IEEE802154_RADIO_CONFIG_CC13X4_CC26X4_IEEE_H_ */
