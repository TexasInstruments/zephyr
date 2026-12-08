/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Private types for the TI CC14xx basic_radio backend.
 * Not part of the public driver API.
 */

#ifndef DRIVERS_BASIC_RADIO_BACKENDS_TI_CC14XX_BASIC_RADIO_CC14XX_H_
#define DRIVERS_BASIC_RADIO_BACKENDS_TI_CC14XX_BASIC_RADIO_CC14XX_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/basic_radio.h>
#include <zephyr/drivers/basic_radio/ti_cc14xx.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include "ti_cc14xx.h"

/* TRX command slots */
#define SLOT_TX   0U
#define SLOT_RX   1U
#define SLOT_TONE 2U

/* TRX stream IDs: TX payload and received packets */
#define STREAM_TX 0U
#define STREAM_RX 1U

/* TRX configuration ID of the main register configuration; 0 is the frontend */
#define CONFIG_ID_PHY 1U

/*
 * Radio state machine. One operation at a time; the radio returns to IDLE
 * before the final event of each operation is reported.
 */
enum radio_state {
	RADIO_STATE_IDLE = 0,
	RADIO_STATE_TX_ACTIVE,
	RADIO_STATE_RX_ACTIVE,
	RADIO_STATE_TONE_ACTIVE,
	RADIO_STATE_CONFIG,
};

/* Progress of the active operation */
enum op_phase {
	/* No operation, or its final event is reported */
	OP_PHASE_NONE = 0,
	/* The work queue sends the operation to the TRX */
	OP_PHASE_SETUP,
	/* Stopped before it was submitted; the work queue reports the end */
	OP_PHASE_CANCELED,
	/* Submitted; the command status from the TRX ends it */
	OP_PHASE_RUNNING,
};

/* Parameters of the TX or RX command stored in its slot on the TRX */
struct cmd_key {
	bool is_valid;
	uint32_t frequency_khz;
	uint16_t option_mask;
	int8_t tx_power_dbm;
	uint8_t pa;
	/* PHYs of one export share configuration and option mask, not the modem */
	uint8_t modem;
	bool repeat;
};

struct basic_radio_cc14xx_config {
	const struct device *trx_dev;
	uint32_t spi_bitrate;
	uint8_t dio2;
	uint8_t dio3;
};

struct basic_radio_cc14xx_data {
	const struct device *dev;

	atomic_t state;
	atomic_t phase;
	/* Incremented for each operation, so late stops and timers are ignored */
	atomic_t op_seq;

	/* Event callback of the active operation */
	basic_radio_callback_t cb;
	void *user_data;

	/* Active PHY, NULL until a PHY is applied */
	const struct basic_radio_cc14xx_phy *phy;

	/* Layer 1 config cache */
	uint32_t cfg_frequency_hz;
	int8_t cfg_tx_power_dbm;
	uint16_t cfg_max_packet_len;

	/* Parameters of the active operation */
	uint32_t op_frequency_hz;
	int8_t op_tx_power_dbm;
	uint16_t op_max_len;
	uint16_t tx_len;
	bool rx_one_shot;
	bool rx_discard;
	uint64_t tone_duration_us;

	/* Configuration held by the TRX; NULL or invalid when unknown */
	const uint32_t *trx_fe_config;
	const uint32_t *trx_config;
	uint8_t trx_rf_mode;
	struct cmd_key tx_key;
	struct cmd_key rx_key;
	/* Configuration IDs to store even if the host lists them, BIT(id), after an NV erase */
	uint8_t force_mask;

	/* The SPI link failed or the TRX stopped answering: reset and reopen it */
	atomic_t trx_fault;
	/* The TRX reported corrupt NV: erase it */
	atomic_t nv_corrupt;

	/* Commands, kept while stored on the TRX */
	TRX_Request_CommandStore cmd_tx;
	TRX_Request_CommandStore cmd_rx;
	TRX_Request_CommandStore cmd_tone;

	/* A request of the work queue completed (step_err set on error) */
	struct k_sem step_sem;
	atomic_t step_err;

	/* The packet being received overflowed the RX buffer */
	bool rx_overflow;
	/* RX ended with packet data still to come; reported after it */
	bool rx_end_pending;
	int rx_end_status;

	struct k_work op_work;
	struct k_work stop_work;
	struct k_work recover_work;
	struct k_work_delayable tone_timer;
	/* Ends an operation whose command status does not come in time */
	struct k_work_delayable watchdog;
	atomic_t stop_type;
	atomic_t stop_seq;
	atomic_t tone_seq;
	atomic_t tone_expired;
	atomic_t watchdog_seq;

	/* Observability counters, written from the TRX callback (single writer) */
	uint32_t rx_ok_count;
	uint32_t rx_dropped_count;
	uint32_t tx_ok_count;
	uint32_t tx_err_count;
};

#endif /* DRIVERS_BASIC_RADIO_BACKENDS_TI_CC14XX_BASIC_RADIO_CC14XX_H_ */
