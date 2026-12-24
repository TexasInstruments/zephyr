/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * 2.4 GHz IEEE 802.15.4 (O-QPSK) driver for CC13x4/CC26x4 (CC1354P10) using
 * the RF core IEEE command API (CMD_IEEE_*). Designed for OpenThread.
 */

#ifndef ZEPHYR_DRIVERS_IEEE802154_IEEE802154_CC13X4_CC26X4_H_
#define ZEPHYR_DRIVERS_IEEE802154_IEEE802154_CC13X4_CC26X4_H_

#include <zephyr/kernel.h>
#include <zephyr/net/net_if.h>
#include <zephyr/net/ieee802154.h>
#include <zephyr/net/ieee802154_radio.h>

#include <ti/drivers/rf/RF.h>

#include <driverlib/rf_common_cmd.h>
#include <driverlib/rf_data_entry.h>
#include <driverlib/rf_ieee_cmd.h>
#include <driverlib/rf_mailbox.h>

#define CC13X4_NUM_RX_BUF CONFIG_IEEE802154_CC13X4_CC26X4_NUM_RX_BUF

/* Bytes the RF core appends to each RX entry: RSSI, corr/CRC, source index, 32-bit timestamp */
#define CC13X4_RX_APPEND_BYTES 7U

/* One length byte + max PSDU (incl. FCS) + appended bytes */
#define CC13X4_RX_BUF_SIZE (1U + IEEE802154_MAX_PHY_PACKET_SIZE + CC13X4_RX_APPEND_BYTES)

#define CC13X4_INVALID_RSSI INT8_MIN

/* Source address matching table sizes (frame pending bit of the ACK) */
#define CC13X4_SRC_MATCH_SHORT_NUM 10
#define CC13X4_SRC_MATCH_EXT_NUM   10
#define CC13X4_SRC_MATCH_NONE      0xFFU

/* IEEE 802.15.4-2006, imm-ACK: 2 octets FCF + 1 octet sequence number + 2 octets FCS */
#define CC13X4_ACK_FRAME_LEN 5U

/* Wait for an ACK: aTurnaroundTime + SHR + PHR + 5-octet ACK (TI OpenThread port) */
#define CC13X4_ACK_WAIT_US (288U + 32U * (1U + 1U + 4U + 5U))

/* Table 23-73/23-74 of the CC13xx/CC26xx TRM */
struct cc13x4_ext_src_match {
	uint32_t srcMatchEn[(CC13X4_SRC_MATCH_EXT_NUM + 31) / 32];
	uint32_t srcPendEn[(CC13X4_SRC_MATCH_EXT_NUM + 31) / 32];
	uint64_t extAddrEnt[CC13X4_SRC_MATCH_EXT_NUM];
} __aligned(4);

struct cc13x4_short_src_match {
	uint32_t srcMatchEn[(CC13X4_SRC_MATCH_SHORT_NUM + 31) / 32];
	uint32_t srcPendEn[(CC13X4_SRC_MATCH_SHORT_NUM + 31) / 32];
	rfc_shortAddrEntry_t shortAddrEnt[CC13X4_SRC_MATCH_SHORT_NUM];
} __aligned(4);

struct ieee802154_cc13x4_cc26x4_data {
	/* Serializes the radio API. Never taken from the RF callbacks. */
	struct k_mutex lock;
	/* Serializes draining of the RX queue */
	struct k_mutex rx_lock;

	RF_Handle rf_handle;
	RF_Object rf_object;

	struct net_if *iface;
	uint8_t mac[8]; /* in big endian */

	ieee802154_event_cb_t event_cb;

	bool is_up; /* RX command is wanted (start() called) */
	bool rx_on_when_idle;
	bool promiscuous;
	bool auto_ack_fpb;
	int16_t tx_power; /* last requested TX power in dBm */
	uint8_t channel;

	/* RX circular queue */
	dataQueue_t rx_queue;
	rfc_dataEntryPointer_t rx_entry[CC13X4_NUM_RX_BUF];
	uint8_t rx_data[CC13X4_NUM_RX_BUF][CC13X4_RX_BUF_SIZE] __aligned(4);
	uint8_t rx_read_idx;
	struct k_work rx_work;

	/* IEEE 802.15.4 radio commands (runtime copies of the templates) */
	volatile rfc_CMD_FS_t cmd_fs;
	volatile rfc_CMD_IEEE_RX_t cmd_ieee_rx;
	volatile rfc_CMD_IEEE_CSMA_t cmd_ieee_csma;
	volatile rfc_CMD_IEEE_TX_t cmd_ieee_tx;
	volatile rfc_CMD_IEEE_RX_ACK_t cmd_ieee_rx_ack;
	volatile rfc_CMD_IEEE_ED_SCAN_t cmd_ieee_ed_scan;
	volatile rfc_CMD_IEEE_MOD_FILT_t cmd_ieee_mod_filt;
	volatile rfc_CMD_IEEE_MOD_SRC_MATCH_t cmd_ieee_mod_src_match;
	volatile rfc_CMD_IEEE_CCA_REQ_t cmd_ieee_cca_req;
	volatile rfc_CMD_RADIO_SETUP_PA_t cmd_radio_setup_pa;

	volatile struct cc13x4_ext_src_match src_match_ext;
	volatile struct cc13x4_short_src_match src_match_short;

	RF_CmdHandle rx_cmd_handle;
	RF_CmdHandle tx_cmd_handle;

	/* ED scan */
	energy_scan_done_cb_t ed_scan_done_cb;
	volatile bool ed_scan_busy;

#ifdef CONFIG_IEEE802154_CC13X4_CC26X4_TX_SEC
	/* MAC keys (previous, current, next) from IEEE802154_CONFIG_MAC_KEYS, imported as PSA keys
	 */
	uint32_t sec_key[3];
	uint8_t sec_key_id[3];
	bool sec_key_valid[3];
	uint32_t sec_frame_counter;
	uint8_t ext_addr[8]; /* local extended address, little endian as set by the filter */
#endif

	/* Last immediate ACK seen by the background RX, used to fill in the TX ACK metadata */
	volatile uint8_t ack_seq;
	volatile int8_t ack_rssi;
	volatile uint8_t ack_lqi;
	volatile bool ack_seen;
};

#endif /* ZEPHYR_DRIVERS_IEEE802154_IEEE802154_CC13X4_CC26X4_H_ */
