/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * TI CC14xx Basic Radio backend.
 *
 * Drives the CC14xx external transceiver (TRX) through the TRX host
 * library, over SPI, behind the Zephyr basic_radio driver API.
 *
 * A PHY is a struct basic_radio_cc14xx_phy passed in basic_radio_config::phy
 * (<zephyr/drivers/basic_radio/ti_cc14xx.h>): a SmartRF Studio export for
 * the TRX, the option mask of one of its operating modes and the default
 * runtime parameters. Certified PHYs come from basic_radio_cc14xx_phy_catalog.c,
 * custom PHYs from the application. Devicetree describes the radio
 * hardware only.
 *
 * The host library may only be called from a thread, and reports through
 * callbacks in interrupt context. The API functions check an operation,
 * own the radio and queue the operation on the backend's work queue, which
 * stores the PHY, the command and the TX payload on the TRX and submits
 * the command. The command status from the TRX ends the operation, in the
 * TRX callback. A failure after the API function returned ends the
 * operation with -EIO.
 *
 * basic_radio_config() only records the PHY and the runtime parameters;
 * the work queue stores a new PHY on the TRX before the next operation.
 *
 * Register configurations are persisted to the TRX NV and identified by
 * their CRC-32, so a TRX that holds them from an earlier boot is not
 * written again (see config_store()).
 *
 * A transport error, or a command status that does not come within
 * CONFIG_BASIC_RADIO_CC14XX_TIMEOUT_MS of a transmission or a stop, ends
 * the active operation with -EIO; the work queue then resets the TRX and
 * opens the host library again before the next request.
 *
 * Not supported: scheduled operations (the TRX time base is not
 * synchronized with the host), timestamps, runtime sync words.
 */

#define DT_DRV_COMPAT ti_cc14xx_basic_radio

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/basic_radio.h>
#include <zephyr/drivers/basic_radio/ti_cc14xx.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "basic_radio_cc14xx.h"

LOG_MODULE_REGISTER(basic_radio_cc14xx, CONFIG_BASIC_RADIO_LOG_LEVEL);

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) <= 1,
	     "basic_radio_cc14xx backend supports at most one enabled instance");

BUILD_ASSERT(CONFIG_TI_CC14XX_INIT_PRIORITY < CONFIG_BASIC_RADIO_INIT_PRIORITY,
	     "the TRX SPI device must be initialized before the radio");

#define INST 0

/* Largest SUN payload with a CRC-32 FCS: 11-bit PHR length minus 4 FCS bytes */
#define SUN_MAX_PAYLOAD     2043U
/* Largest generic FSK payload: 8-bit length field */
#define GEN_FSK_MAX_PAYLOAD 255U
#define MAX_PACKET_LEN      MIN(CONFIG_BASIC_RADIO_MAX_PACKET_LEN, SUN_MAX_PAYLOAD)

/* Payload headers exchanged with the TRX; SUN FSK and SUN O-QPSK have the same size */
#define HDR_MAX_LEN sizeof(TRX_PayloadHeader_SunFSK)

BUILD_ASSERT(sizeof(TRX_PayloadHeader_SUNOQPSK) == HDR_MAX_LEN);
BUILD_ASSERT(sizeof(TRX_PayloadHeader_GenFSK) <= HDR_MAX_LEN);

/* Appended by the TRX after a received payload: RSSI (1 byte), TRX time (4 bytes) */
#define RX_META_LEN 5U

/* Commands carry the frequency in kHz */
#define FREQ_STEP_HZ 1000U

#define TRX_TIMEOUT K_MSEC(CONFIG_BASIC_RADIO_CC14XX_TIMEOUT_MS)

/* Wait after TRX_Host_open() before the first request, as for the prop_rf backend */
#define HOST_OPEN_DELAY K_MSEC(100)

/* Events of a stored command: its store, submit and final status */
#define CMD_EVENTS                                                                                 \
	(TRX_EventCmdStoreComplete | TRX_EventCmdSubmitComplete | TRX_EventCmdStatus |             \
	 TRX_EventStopStatus | TRX_EventLastStatusError)

#if defined(CONFIG_BASIC_RADIO_CC14XX_DEFAULT_PHY)
#define DEFAULT_PHY basic_radio_cc14xx_phy_default
#else
#define DEFAULT_PHY NULL
#endif

static uint8_t tx_buf[HDR_MAX_LEN + MAX_PACKET_LEN];
static uint8_t rx_buf[HDR_MAX_LEN + MAX_PACKET_LEN + RX_META_LEN];

static K_KERNEL_STACK_DEFINE(workq_stack, CONFIG_BASIC_RADIO_CC14XX_WORKQ_STACK_SIZE);
static struct k_work_q workq;

/* Parameter checks against a PHY */

/* Carrier frequency inside the characterized range of a PHY, on the 1 kHz grid */
static bool frequency_is_valid(const struct basic_radio_cc14xx_phy *phy, uint64_t frequency_hz)
{
	return (frequency_hz >= phy->frequency_min) && (frequency_hz <= phy->frequency_max) &&
	       ((frequency_hz % FREQ_STEP_HZ) == 0U);
}

/* Power of a table entry in half dB */
static int power_half_db(TRX_TxPower level)
{
	return (level.dBm * 2) + level.fraction;
}

/* Half dB to whole dBm, rounded down */
static int half_db_floor(int half_db)
{
	return (half_db >= 0) ? (half_db / 2) : -((1 - half_db) / 2);
}

/* TX power range of the PA table of a PHY, in whole dBm inside the table */
static void power_range_get(const struct basic_radio_cc14xx_phy *phy, int8_t *min_dbm,
			    int8_t *max_dbm)
{
	const TRX_TxPowerLevels *table = phy->power_levels;
	int min_half = power_half_db(table->powerLevels[0]);
	int max_half = min_half;

	for (uint8_t i = 1U; i < table->numEntries; i++) {
		int half = power_half_db(table->powerLevels[i]);

		min_half = MIN(min_half, half);
		max_half = MAX(max_half, half);
	}

	/* Round the minimum up and the maximum down */
	*min_dbm = (int8_t)-half_db_floor(-min_half);
	*max_dbm = (int8_t)half_db_floor(max_half);
}

/*
 * TX power inside the PA table of a PHY. The TRX uses the highest table
 * entry at or below the requested power.
 */
static bool tx_power_is_valid(const struct basic_radio_cc14xx_phy *phy, int8_t tx_power_dbm)
{
	int8_t min_dbm;
	int8_t max_dbm;

	power_range_get(phy, &min_dbm, &max_dbm);

	return (tx_power_dbm >= min_dbm) && (tx_power_dbm <= max_dbm);
}

/* A PHY object the backend can drive */
static bool phy_is_valid(const struct basic_radio_cc14xx_phy *phy)
{
	return (phy->fe_config != NULL) && (phy->fe_config_len != NULL) && (phy->config != NULL) &&
	       (phy->config_len != NULL) && (phy->power_levels != NULL) &&
	       (phy->power_levels->numEntries != 0U) &&
	       (phy->frequency_min <= phy->frequency_max) &&
	       (phy->frame < BASIC_RADIO_CC14XX_FRAME_COUNT);
}

/* Frame format of a PHY */

static bool frame_is_sun_oqpsk(uint8_t frame)
{
	return (frame >= BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM0) &&
	       (frame <= BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM3);
}

/* Size of the payload header exchanged with the TRX before the payload */
static size_t frame_hdr_len(uint8_t frame)
{
	return (frame == BASIC_RADIO_CC14XX_FRAME_GEN_FSK) ? sizeof(TRX_PayloadHeader_GenFSK)
							     : HDR_MAX_LEN;
}

/* Largest payload the length field of a frame format carries, within the buffers */
static uint16_t frame_max_len(uint8_t frame)
{
	uint16_t max_len = (frame == BASIC_RADIO_CC14XX_FRAME_GEN_FSK) ? GEN_FSK_MAX_PAYLOAD
								       : SUN_MAX_PAYLOAD;

	return MIN(max_len, MAX_PACKET_LEN);
}

static uint8_t frame_modem(uint8_t frame)
{
	return frame_is_sun_oqpsk(frame) ? TRX_RadioCommand_Modem_OQPSK
					 : TRX_RadioCommand_Modem_FSK;
}

/* Payload length from the header of a received packet */
static uint16_t frame_rx_len(uint8_t frame, const uint8_t *hdr)
{
	if (frame == BASIC_RADIO_CC14XX_FRAME_GEN_FSK) {
		return ((const TRX_PayloadHeader_GenFSK *)hdr)->length;
	}

	/* SUN FSK and SUN O-QPSK headers both start with the 16-bit length */
	return ((const TRX_PayloadHeader_Common *)hdr)->length;
}

/* Payload header of a packet to send */
static void frame_tx_hdr_set(uint8_t frame, uint8_t *hdr, uint16_t len)
{
	memset(hdr, 0, HDR_MAX_LEN);

	if (frame == BASIC_RADIO_CC14XX_FRAME_GEN_FSK) {
		((TRX_PayloadHeader_GenFSK *)hdr)->length = (uint8_t)len;

		return;
	}

	if (frame_is_sun_oqpsk(frame)) {
		TRX_PayloadHeader_SUNOQPSK *oqpsk = (TRX_PayloadHeader_SUNOQPSK *)hdr;

		/* Rate modes 0 to 3 follow each other in both enumerations */
		oqpsk->length = len;
		oqpsk->rate_mode = frame - BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM0;
		oqpsk->modulation = TRX_PayloadHeader_Modulation_OQPSK;

		return;
	}

	/* SUN FSK PHR: whitened, CRC-32 FCS */
	TRX_PayloadHeader_SunFSK *fsk = (TRX_PayloadHeader_SunFSK *)hdr;

	fsk->length = len;
	fsk->whitening = 1U;
	fsk->fcs_mode = 0U;
	fsk->mode_switch = 0U;
	fsk->modulation = TRX_PayloadHeader_Modulation_FSK;
}

/* Final status of a TRX command as reported in basic_radio_evt::status */
static int status_to_errno(uint8_t status)
{
	switch (status) {
	case TRX_CommandStatus_Finished:
	case TRX_CommandStatus_GracefulStopTimeout:
		return 0;

	case TRX_CommandStatus_DescheduledApi:
	case TRX_CommandStatus_GracefulStopApi:
	case TRX_CommandStatus_HardStopApi:
		return -ECANCELED;

	case TRX_CommandStatus_RejectedStart:
	case TRX_CommandStatus_Error_StartTooLate:
		return -ETIME;

	case TRX_CommandStatus_Error_RxBufferCorruption:
	case TRX_CommandStatus_Error_RxFifo:
		return -ENOBUFS;

	default:
		return -EIO;
	}
}

/* Operation end */

/* Slot of the command of an operation state */
static uint8_t state_slot(enum radio_state state)
{
	switch (state) {
	case RADIO_STATE_RX_ACTIVE:
		return SLOT_RX;

	case RADIO_STATE_TONE_ACTIVE:
		return SLOT_TONE;

	default:
		return SLOT_TX;
	}
}

static enum basic_radio_evt_type final_evt_type(enum radio_state state)
{
	switch (state) {
	case RADIO_STATE_RX_ACTIVE:
		return BASIC_RADIO_EVT_RX_DONE;

	case RADIO_STATE_TONE_ACTIVE:
		return BASIC_RADIO_EVT_TONE_DONE;

	default:
		return BASIC_RADIO_EVT_TX_DONE;
	}
}

/*
 * Report the final event of the active operation if it is in phase @p from.
 * The radio is idle before the callback runs, so the callback can start
 * the next operation. Returns false if the operation was not in @p from
 * (already ended, or in another phase).
 */
static bool op_end(struct basic_radio_cc14xx_data *data, enum op_phase from, int status)
{
	enum radio_state state = (enum radio_state)atomic_get(&data->state);
	basic_radio_callback_t cb = data->cb;
	void *user_data = data->user_data;

	if (!atomic_cas(&data->phase, from, OP_PHASE_NONE)) {
		return false;
	}

	struct basic_radio_evt evt = {
		.type = final_evt_type(state),
		.status = status,
	};

	(void)k_work_cancel_delayable(&data->tone_timer);
	(void)k_work_cancel_delayable(&data->watchdog);
	data->rx_end_pending = false;
	atomic_set(&data->state, RADIO_STATE_IDLE);
	cb(data->dev, &evt, user_data);

	return true;
}

/* End an operation that failed or was stopped before it was submitted */
static void op_end_unsubmitted(struct basic_radio_cc14xx_data *data, int status)
{
	if (!op_end(data, OP_PHASE_SETUP, status)) {
		(void)op_end(data, OP_PHASE_CANCELED, -ECANCELED);
	}
}

/* TRX callback, in interrupt context */

static void rx_packet_report(struct basic_radio_cc14xx_data *data)
{
	/* The PHY does not change while an operation runs */
	uint8_t frame = data->phy->frame;
	size_t hdr_len = frame_hdr_len(frame);
	uint16_t len = frame_rx_len(frame, rx_buf);

	/* Longer packets do not fit the RX buffer or exceed the configured maximum */
	if (data->rx_overflow || (len > data->op_max_len)) {
		data->rx_dropped_count++;

		return;
	}

	int8_t rssi = (int8_t)rx_buf[hdr_len + len];
	struct basic_radio_evt evt = {
		.type = BASIC_RADIO_EVT_RX_PKT,
		.data = data->rx_discard ? NULL : &rx_buf[hdr_len],
		.len = data->rx_discard ? 0U : len,
		.info = {.rssi = (rssi == TRX_RSSI_INVALID) ? BASIC_RADIO_RSSI_INVALID : rssi},
	};

	data->rx_ok_count++;
	data->cb(data->dev, &evt, data->user_data);
}

static void rx_stream_handle(struct basic_radio_cc14xx_data *data, uint64_t events)
{
	bool is_receiving = (atomic_get(&data->state) == RADIO_STATE_RX_ACTIVE) &&
			    (atomic_get(&data->phase) == OP_PHASE_RUNNING);

	if ((events & TRX_EventStreamStoreOverflow) != 0U) {
		data->rx_overflow = true;
	}

	if ((events & TRX_EventFinalStreamStoreReceived) == 0U) {
		return;
	}

	if (is_receiving) {
		rx_packet_report(data);
	}

	data->rx_overflow = false;

	/* The command ended before the data of its last packet came in */
	if (is_receiving && data->rx_end_pending) {
		(void)op_end(data, OP_PHASE_RUNNING, data->rx_end_status);
	}
}

static void cmd_status_handle(struct basic_radio_cc14xx_data *data,
			      const TRX_Request_CommandStatus *cs)
{
	int status = status_to_errno(cs->status);

	/* Status of a command that is not the active operation's, e.g. after its end */
	if (cs->slot != state_slot((enum radio_state)atomic_get(&data->state))) {
		return;
	}

	switch (cs->slot) {
	case SLOT_TX:
		if (status == 0) {
			data->tx_ok_count++;
		} else {
			data->tx_err_count++;
		}

		break;

	case SLOT_RX: {
		const TRX_Request_CommandStatus_Params_Rx *rx =
			(const TRX_Request_CommandStatus_Params_Rx *)cs->params;

		/* Packets still on their way are reported before RX_DONE */
		if (rx->pending_rx != 0U) {
			data->rx_end_status = status;
			data->rx_end_pending = true;

			return;
		}

		break;
	}

	case SLOT_TONE:
		/* The stop of the tone timer is the programmed end of the tone */
		if ((status == -ECANCELED) && (atomic_get(&data->tone_expired) != 0)) {
			status = 0;
		}

		break;

	default:
		return;
	}

	(void)op_end(data, OP_PHASE_RUNNING, status);
}

static void trx_callback(TRX_Host_Handle handle, uintptr_t cmd_stream_or_config,
			 TRX_Request *request, uint64_t events, uintptr_t arg)
{
	const struct device *dev = (const struct device *)arg;
	struct basic_radio_cc14xx_data *data = dev->data;

	ARG_UNUSED(handle);
	ARG_UNUSED(cmd_stream_or_config);

	if ((events & TRX_EventLastStatusError) != 0U) {
		const TRX_Request_LastStatus *ls = (const TRX_Request_LastStatus *)request;

		LOG_ERR("TRX request %u failed: status %u", ls->req, ls->status);

		/* A rejected submit ends the operation; no command status follows */
		if (ls->req == Req_CMD_SUBMIT) {
			(void)op_end(data, OP_PHASE_RUNNING, -EIO);

			return;
		}

		/* A failed stop leaves the command to end on its own */
		if (ls->req == Req_CMD_STOP) {
			return;
		}

		/* Other requests are made, and waited for, by the work queue */
		atomic_set(&data->step_err, 1);
		k_sem_give(&data->step_sem);

		return;
	}

	if ((events & (TRX_EventCmdStoreComplete | TRX_EventStreamStoreComplete |
		       TRX_EventConfigStoreComplete | TRX_EventConfigPersistComplete |
		       TRX_EventDeviceConfigStoreComplete | TRX_EventSetRfModeComplete |
		       TRX_EventNvEraseComplete)) != 0U) {
		k_sem_give(&data->step_sem);
	}

	if ((events & (TRX_EventStreamStoreReceived | TRX_EventFinalStreamStoreReceived |
		       TRX_EventStreamStoreOverflow)) != 0U) {
		rx_stream_handle(data, events);
	}

	if ((events & TRX_EventCmdStatus) != 0U) {
		cmd_status_handle(data, (const TRX_Request_CommandStatus *)request);
	}
}

/*
 * The TRX can no longer be trusted: end the active operation with -EIO and
 * have the work queue reset and reopen the TRX. An operation being set up
 * fails its pending request; a submitted one gets no command status.
 */
static void trx_fault_raise(struct basic_radio_cc14xx_data *data)
{
	atomic_set(&data->trx_fault, 1);
	atomic_set(&data->step_err, 1);
	k_sem_give(&data->step_sem);
	(void)op_end(data, OP_PHASE_RUNNING, -EIO);
	(void)k_work_submit_to_queue(&workq, &data->recover_work);
}

static void general_callback(TRX_Host_Handle handle, uintptr_t cmd_stream_or_config,
			     TRX_Request *request, uint64_t events, uintptr_t arg)
{
	const struct device *dev = (const struct device *)arg;
	struct basic_radio_cc14xx_data *data = dev->data;

	ARG_UNUSED(handle);
	ARG_UNUSED(cmd_stream_or_config);
	ARG_UNUSED(request);

	/* The host library needs a reset after a transport error */
	if ((events & TRX_EventTransportError) != 0U) {
		LOG_ERR("TRX transport error");
		trx_fault_raise(data);
	}

	if ((events & TRX_EventNvCorrupt) != 0U) {
		LOG_ERR("TRX NV corrupt");
		atomic_set(&data->nv_corrupt, 1);
		(void)k_work_submit_to_queue(&workq, &data->recover_work);
	}
}

/* TRX requests, in thread context */

static void step_begin(struct basic_radio_cc14xx_data *data)
{
	k_sem_reset(&data->step_sem);
	atomic_clear(&data->step_err);
}

/* Wait for the request started after step_begin() */
static int step_wait(struct basic_radio_cc14xx_data *data, TRX_Host_Status s, const char *what)
{
	if (s != TRX_Host_Success) {
		LOG_ERR("%s: host status %d", what, s);

		return -EIO;
	}

	if (k_sem_take(&data->step_sem, TRX_TIMEOUT) != 0) {
		LOG_ERR("%s: no response from the TRX", what);

		return -EIO;
	}

	return (atomic_get(&data->step_err) != 0) ? -EIO : 0;
}

/*
 * Make a register configuration the one with its ID on the TRX, persisted
 * to the TRX NV.
 *
 * The reference of a configuration is the CRC-32 of its content, so it is
 * the same across builds and boots. TRX_Host_open() lists the
 * configurations the TRX holds, persisted ones included, and the host
 * library then refuses to store one with the same ID and reference
 * (TRX_Host_Config_Exists): the TRX has it, and NV is not written again.
 *
 * A configuration is persisted after it is stored. A persisted
 * configuration survives a TRX reset and does not use the fragment table
 * of the TRX, which holds at most TRX_Request_StreamStore_maxNumFragments
 * stream and configuration fragments in RAM.
 */
static int config_store(struct basic_radio_cc14xx_data *data, uint8_t id, const uint32_t *config,
			uint32_t len, const char *what)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	uint32_t reference = crc32_ieee((const uint8_t *)config, len);
	bool force = (data->force_mask & BIT(id)) != 0U;
	int ret;

	step_begin(data);

	TRX_Host_Status s = ti_cc14xx_store_config(
		cfg->trx_dev, id, (uint8_t *)config, (uint16_t)len, reference, force, trx_callback,
		TRX_EventConfigStoreComplete | TRX_EventConfigPersistComplete |
			TRX_EventLastStatusError);

	if (s == TRX_Host_Config_Exists) {
		return 0;
	}

	ret = step_wait(data, s, what);

	if (ret != 0) {
		return ret;
	}

	data->force_mask &= (uint8_t)~BIT(id);

	step_begin(data);

	ret = step_wait(data, ti_cc14xx_persist_config(cfg->trx_dev, id), "persist config");

	/* The configuration is stored and usable; it is lost only at a TRX reset */
	if (ret != 0) {
		LOG_WRN("config %u not persisted", id);
	}

	return 0;
}

/* Erase the TRX NV after it reported corruption; every configuration is stored again */
static int nv_erase(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	int ret;

	step_begin(data);
	ret = step_wait(data, ti_cc14xx_erase_nv(cfg->trx_dev, trx_callback), "erase NV");

	if (ret != 0) {
		return ret;
	}

	atomic_clear(&data->nv_corrupt);

	/* The host still lists the erased configurations */
	data->force_mask = (uint8_t)(BIT(TRX_CONFIG_ID_FRONTEND) | BIT(CONFIG_ID_PHY));
	data->trx_fe_config = NULL;
	data->trx_config = NULL;

	return 0;
}

/*
 * Bring the TRX to the active PHY: RF firmware mode, frontend and main
 * register configurations. Each is stored only when it differs from what
 * the TRX holds; PHYs of one export share their configurations.
 */
static int phy_sync(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	int ret;

	if (phy->rf_mode != data->trx_rf_mode) {
		step_begin(data);
		ret = step_wait(data,
				ti_cc14xx_util_set_rf_mode(cfg->trx_dev, (TRX_RfMode)phy->rf_mode,
							   trx_callback),
				"set RF mode");

		/* The configurations are stored again for the new firmware */
		data->trx_fe_config = NULL;
		data->trx_config = NULL;

		if (ret != 0) {
			return ret;
		}

		data->trx_rf_mode = phy->rf_mode;
	}

	if (phy->fe_config != data->trx_fe_config) {
		data->trx_fe_config = NULL;
		ret = config_store(data, TRX_CONFIG_ID_FRONTEND, phy->fe_config,
				   *phy->fe_config_len, "store frontend config");

		if (ret != 0) {
			return ret;
		}

		data->trx_fe_config = phy->fe_config;
	}

	if (phy->config != data->trx_config) {
		data->trx_config = NULL;
		data->tx_key.is_valid = false;
		data->rx_key.is_valid = false;
		ret = config_store(data, CONFIG_ID_PHY, phy->config, *phy->config_len,
				   "store PHY config");

		if (ret != 0) {
			return ret;
		}

		data->trx_config = phy->config;
	}

	return 0;
}

/*
 * Open the host library on a TRX just out of reset: device configuration
 * (DIO routing, clock, power policy, RF firmware) and the RX stream. The
 * TRX holds no command and only its persisted configurations.
 */
static int trx_open(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	int ret;

	TRX_Host_Params params = {
		.bitRate = cfg->spi_bitrate,
		.generalCb = general_callback,
		.arg = (uintptr_t)data->dev,
	};

	data->trx_fe_config = NULL;
	data->trx_config = NULL;
	data->tx_key.is_valid = false;
	data->rx_key.is_valid = false;

	ret = ti_cc14xx_host_open(cfg->trx_dev, &params);

	if (ret != 0) {
		LOG_ERR("TRX host open failed: %d", ret);

		return ret;
	}

	k_sleep(HOST_OPEN_DELAY);

	data->trx_rf_mode = (phy != NULL) ? phy->rf_mode : TRX_RfMode_SUN;

	TRX_DeviceConfigData device_cfg = {
		.dioConfig = {
			.dio0 = DIO0_UNCHANGED,
			.dio2 = (TRX_Dio2Config)cfg->dio2,
			.dio3 = (TRX_Dio3Config)cfg->dio3,
			.dio4 = DIO4_UNCHANGED,
			.dio5 = DIO5_UNCHANGED,
			.dio6 = DIO6_UNCHANGED,
		},
		.clockConfig = TRX_ClockConfig_XOSC,
		.powerMode = {
			.dwellTimeUs = 0U,
			.powerPolicy = TRX_PowerPolicy_StandbyDisallow,
		},
		.rfMode = (TRX_RfMode)data->trx_rf_mode,
	};

	step_begin(data);
	ret = step_wait(data, ti_cc14xx_store_device_config(cfg->trx_dev, device_cfg, trx_callback),
			"store device config");

	if (ret != 0) {
		return ret;
	}

	/* The RX stream stays registered; each packet restarts at the start of rx_buf */
	if (ti_cc14xx_register_rx_stream(cfg->trx_dev, STREAM_RX, rx_buf, sizeof(rx_buf),
					 trx_callback, TRX_EventFinalStreamStoreReceived) !=
	    TRX_Host_Success) {
		LOG_ERR("RX stream registration failed");

		return -EIO;
	}

	if (atomic_get(&data->nv_corrupt) != 0) {
		return nv_erase(data);
	}

	return 0;
}

/* Reset the TRX and open the host library again, after a fault */
static int trx_recover(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	int ret;

	LOG_WRN("resetting the TRX");

	ti_cc14xx_host_close(cfg->trx_dev);
	ret = ti_cc14xx_reset(cfg->trx_dev);

	if (ret == 0) {
		ret = trx_open(data);
	}

	if (ret != 0) {
		LOG_ERR("TRX recovery failed: %d", ret);

		return -EIO;
	}

	atomic_clear(&data->trx_fault);

	return 0;
}

/* Recover from a fault or NV corruption before the next request, on the work queue */
static int trx_maintain(struct basic_radio_cc14xx_data *data)
{
	if (atomic_get(&data->trx_fault) != 0) {
		return trx_recover(data);
	}

	if (atomic_get(&data->nv_corrupt) != 0) {
		return nv_erase(data);
	}

	return 0;
}

static void recover_work_handler(struct k_work *work)
{
	struct basic_radio_cc14xx_data *data =
		CONTAINER_OF(work, struct basic_radio_cc14xx_data, recover_work);

	/* An operation set up meanwhile recovers on its own, in op_work_handler */
	if (atomic_get(&data->phase) == OP_PHASE_NONE) {
		(void)trx_maintain(data);
	}
}

/* Expect the command status of the active operation within TRX_TIMEOUT */
static void watchdog_arm(struct basic_radio_cc14xx_data *data)
{
	atomic_set(&data->watchdog_seq, atomic_get(&data->op_seq));
	(void)k_work_reschedule_for_queue(&workq, &data->watchdog, TRX_TIMEOUT);
}

/* Work queue: the TRX did not end the operation in time; it is no longer trusted */
static void watchdog_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct basic_radio_cc14xx_data *data =
		CONTAINER_OF(dwork, struct basic_radio_cc14xx_data, watchdog);

	if ((atomic_get(&data->phase) != OP_PHASE_RUNNING) ||
	    (atomic_get(&data->op_seq) != atomic_get(&data->watchdog_seq))) {
		return;
	}

	LOG_ERR("no command status from the TRX");
	trx_fault_raise(data);
}

/* Common fields of a command for slot @p slot */
static void cmd_init(TRX_Request_CommandStore *cmd, uint8_t slot, uint8_t cmd_id)
{
	memset(cmd, 0, sizeof(*cmd));
	cmd->slot = slot;
	cmd->cmd_id = cmd_id;
	cmd->trigger = Command_Trigger_Immediate;
	cmd->conflict_policy = TRX_ConflictPolicy_AlwaysInterrupt;
	cmd->allow_delay = 0U;
}

/* Store a command in its slot, without submitting it */
static int cmd_store(struct basic_radio_cc14xx_data *data, TRX_Request_CommandStore *cmd,
		     const char *what)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;

	step_begin(data);

	return step_wait(data, ti_cc14xx_store_cmds(cfg->trx_dev, cmd, 1U, NULL, trx_callback,
						    CMD_EVENTS),
			 what);
}

static bool cmd_key_equal(const struct cmd_key *a, const struct cmd_key *b)
{
	return a->is_valid && b->is_valid && (a->frequency_khz == b->frequency_khz) &&
	       (a->option_mask == b->option_mask) && (a->tx_power_dbm == b->tx_power_dbm) &&
	       (a->pa == b->pa) && (a->modem == b->modem) && (a->repeat == b->repeat);
}

/* TX command, stored only when its parameters changed, then the payload */
static int tx_setup(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	struct cmd_key key = {
		.is_valid = true,
		.frequency_khz = data->op_frequency_hz / FREQ_STEP_HZ,
		.option_mask = phy->option_mask,
		.tx_power_dbm = data->op_tx_power_dbm,
		.pa = phy->pa,
		.modem = frame_modem(phy->frame),
	};
	int ret;

	if (!cmd_key_equal(&key, &data->tx_key)) {
		TRX_Request_CommandStore *cmd = &data->cmd_tx;

		cmd_init(cmd, SLOT_TX, TRX_RadioCommand_Transmit);
		cmd->params.tx.phy0.config_id = CONFIG_ID_PHY;
		cmd->params.tx.phy0.option_mask = phy->option_mask;
		cmd->params.tx.stream_id = STREAM_TX;
		cmd->params.tx.frequency = key.frequency_khz;
		cmd->params.tx.modem = key.modem;
		cmd->params.tx.pa = phy->pa;
		cmd->params.tx.power.dBm = data->op_tx_power_dbm;
		cmd->params.tx.power.fraction = 0U;

		data->tx_key.is_valid = false;
		ret = cmd_store(data, cmd, "store TX command");

		if (ret != 0) {
			return ret;
		}

		data->tx_key = key;
	}

	uint16_t stream_len = (uint16_t)(frame_hdr_len(phy->frame) + data->tx_len);

	step_begin(data);

	return step_wait(data,
			 ti_cc14xx_store_stream(cfg->trx_dev, STREAM_TX, tx_buf, stream_len,
						Stream_Retention_Flush_Streaming, trx_callback,
						TRX_EventStreamStoreComplete |
							TRX_EventLastStatusError),
			 "store TX payload");
}

/* RX command, stored only when its parameters changed */
static int rx_setup(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	struct cmd_key key = {
		.is_valid = true,
		.frequency_khz = data->op_frequency_hz / FREQ_STEP_HZ,
		.option_mask = phy->option_mask,
		.modem = frame_modem(phy->frame),
		.repeat = !data->rx_one_shot,
	};
	int ret;

	data->rx_overflow = false;
	data->rx_end_pending = false;

	if (cmd_key_equal(&key, &data->rx_key)) {
		return 0;
	}

	TRX_Request_CommandStore *cmd = &data->cmd_rx;

	cmd_init(cmd, SLOT_RX, TRX_RadioCommand_Receive);
	cmd->params.rx.phy0.config_id = CONFIG_ID_PHY;
	cmd->params.rx.phy0.option_mask = phy->option_mask;
	cmd->params.rx.stream_id = STREAM_RX;
	cmd->params.rx.frequency = key.frequency_khz;
	cmd->params.rx.modem = key.modem;
	cmd->params.rx.stream_early = 1U;
	/* No timeout: RX runs until the first packet (one-shot) or a stop */
	cmd->params.rx.timeout = 0U;
	/* Applies to FSK PHYs only; the TRX ignores it for O-QPSK */
	cmd->params.rx.search_strategy = TRX_Rx_SearchStrategy_Sync;
	cmd->params.rx.repeat = key.repeat ? 1U : 0U;

	data->rx_key.is_valid = false;
	ret = cmd_store(data, cmd, "store RX command");

	if (ret != 0) {
		return ret;
	}

	data->rx_key = key;

	return 0;
}

/* Unmodulated carrier from the TX test command */
static int tone_setup(struct basic_radio_cc14xx_data *data)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	TRX_Request_CommandStore *cmd = &data->cmd_tone;

	cmd_init(cmd, SLOT_TONE, TRX_RadioCommand_TransmitTest);
	cmd->params.txTest.phy0.config_id = CONFIG_ID_PHY;
	cmd->params.txTest.phy0.option_mask = phy->option_mask;
	cmd->params.txTest.stream_id = STREAM_TX;
	cmd->params.txTest.frequency = data->op_frequency_hz / FREQ_STEP_HZ;
	cmd->params.txTest.mode = TRX_TxTestMode_Unmodulated;
	cmd->params.txTest.modem = frame_modem(phy->frame);
	cmd->params.txTest.pa = phy->pa;
	cmd->params.txTest.power.dBm = data->op_tx_power_dbm;
	cmd->params.txTest.power.fraction = 0U;
	cmd->params.txTest.pattern = 0x55U;

	atomic_clear(&data->tone_expired);

	return cmd_store(data, cmd, "store tone command");
}

/* Work queue: send the active operation to the TRX and submit it */
static void op_work_handler(struct k_work *work)
{
	struct basic_radio_cc14xx_data *data =
		CONTAINER_OF(work, struct basic_radio_cc14xx_data, op_work);
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;
	enum radio_state state = (enum radio_state)atomic_get(&data->state);
	uint8_t slot = state_slot(state);
	int ret;

	/* Stopped before the work ran */
	if (atomic_get(&data->phase) == OP_PHASE_CANCELED) {
		(void)op_end(data, OP_PHASE_CANCELED, -ECANCELED);

		return;
	}

	ret = trx_maintain(data);

	if (ret == 0) {
		ret = phy_sync(data);
	}

	if (ret == 0) {
		switch (state) {
		case RADIO_STATE_TX_ACTIVE:
			ret = tx_setup(data);
			break;

		case RADIO_STATE_RX_ACTIVE:
			ret = rx_setup(data);
			break;

		case RADIO_STATE_TONE_ACTIVE:
			ret = tone_setup(data);
			break;

		default:
			return;
		}
	}

	if (ret != 0) {
		op_end_unsubmitted(data, -EIO);

		return;
	}

	/* Submit unless a stop came first */
	if (!atomic_cas(&data->phase, OP_PHASE_SETUP, OP_PHASE_RUNNING)) {
		(void)op_end(data, OP_PHASE_CANCELED, -ECANCELED);

		return;
	}

	if (ti_cc14xx_submit_cmd(cfg->trx_dev, slot) != TRX_Host_Success) {
		LOG_ERR("submit to slot %u failed", slot);
		(void)op_end(data, OP_PHASE_RUNNING, -EIO);

		return;
	}

	/* A transmission ends on its own; RX and tones end on a stop, watched from there */
	if (state == RADIO_STATE_TX_ACTIVE) {
		watchdog_arm(data);
	}

	if ((state == RADIO_STATE_TONE_ACTIVE) && (data->tone_duration_us != 0U)) {
		atomic_set(&data->tone_seq, atomic_get(&data->op_seq));
		(void)k_work_schedule_for_queue(&workq, &data->tone_timer,
						K_USEC(data->tone_duration_us));
	}
}

/* Work queue: stop the submitted command of the operation that asked for it */
static void stop_work_handler(struct k_work *work)
{
	struct basic_radio_cc14xx_data *data =
		CONTAINER_OF(work, struct basic_radio_cc14xx_data, stop_work);
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;

	if ((atomic_get(&data->phase) != OP_PHASE_RUNNING) ||
	    (atomic_get(&data->op_seq) != atomic_get(&data->stop_seq))) {
		return;
	}

	enum radio_state state = (enum radio_state)atomic_get(&data->state);

	/* The final event follows with the command status */
	if (ti_cc14xx_stop_cmd(cfg->trx_dev, state_slot(state),
			       (TRX_Command_StopType)atomic_get(&data->stop_type)) !=
	    TRX_Host_Success) {
		LOG_ERR("stop failed");
	}

	watchdog_arm(data);
}

/* Work queue: end a tone after its duration */
static void tone_timer_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct basic_radio_cc14xx_data *data =
		CONTAINER_OF(dwork, struct basic_radio_cc14xx_data, tone_timer);
	const struct basic_radio_cc14xx_config *cfg = data->dev->config;

	if ((atomic_get(&data->state) != RADIO_STATE_TONE_ACTIVE) ||
	    (atomic_get(&data->phase) != OP_PHASE_RUNNING) ||
	    (atomic_get(&data->op_seq) != atomic_get(&data->tone_seq))) {
		return;
	}

	atomic_set(&data->tone_expired, 1);

	if (ti_cc14xx_stop_cmd(cfg->trx_dev, SLOT_TONE, TRX_Command_StopType_Graceful) !=
	    TRX_Host_Success) {
		LOG_ERR("tone stop failed");
	}

	watchdog_arm(data);
}

/* Own the radio for an operation; the work queue sends it to the TRX */
static bool op_own(struct basic_radio_cc14xx_data *data, enum radio_state state,
		   basic_radio_callback_t cb, void *user_data)
{
	if (!atomic_cas(&data->state, RADIO_STATE_IDLE, state)) {
		return false;
	}

	atomic_inc(&data->op_seq);
	data->cb = cb;
	data->user_data = user_data;

	return true;
}

static int op_queue(struct basic_radio_cc14xx_data *data)
{
	atomic_set(&data->phase, OP_PHASE_SETUP);

	if (k_work_submit_to_queue(&workq, &data->op_work) < 0) {
		atomic_set(&data->phase, OP_PHASE_NONE);

		return -EIO;
	}

	return 0;
}

/* Driver API: Configuration */

/* Check a configuration against the PHY and record it; the caller owns the radio */
static int config_apply(struct basic_radio_cc14xx_data *data, const struct basic_radio_config *cfg)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;

	/* Opaque pointer of a PHY defined with BASIC_RADIO_CC14XX_PHY_DEFINE() */
	if (cfg->phy != NULL) {
		phy = (const struct basic_radio_cc14xx_phy *)cfg->phy;
	}

	if (phy == NULL) {
		LOG_ERR("no active PHY");

		return -ENODEV;
	}

	if (!phy_is_valid(phy)) {
		LOG_ERR("PHY %p is incomplete", (const void *)phy);

		return -ENOTSUP;
	}

	bool is_new_phy = (phy != data->phy);

	/* A field without its flag keeps its value, or takes the default of a newly selected PHY */
	uint64_t frequency = is_new_phy ? phy->frequency : data->cfg_frequency_hz;
	int8_t tx_power = is_new_phy ? phy->tx_power : data->cfg_tx_power_dbm;
	uint16_t phy_max_len = frame_max_len(phy->frame);
	/* Kept across PHY changes, reduced to what the new PHY's length field carries */
	uint16_t max_len = MIN(data->cfg_max_packet_len, phy_max_len);

	if ((cfg->flags & BASIC_RADIO_CFG_FREQUENCY) != 0U) {
		frequency = cfg->frequency_hz;
	}

	if ((cfg->flags & BASIC_RADIO_CFG_TX_POWER) != 0U) {
		tx_power = cfg->tx_power_dbm;
	}

	if ((cfg->flags & BASIC_RADIO_CFG_MAX_PACKET_LEN) != 0U) {
		max_len = cfg->max_packet_len;

		if ((max_len == 0U) || (max_len > phy_max_len)) {
			LOG_ERR("max_packet_len %u outside 1..%u", max_len, phy_max_len);

			return -EINVAL;
		}
	}

	if (!frequency_is_valid(phy, frequency)) {
		LOG_ERR("frequency %llu outside the range or 1 kHz grid of PHY %p",
			(unsigned long long)frequency, (const void *)phy);

		return -EINVAL;
	}

	if (!tx_power_is_valid(phy, tx_power)) {
		LOG_ERR("TX power %d dBm outside the power table of PHY %p", tx_power,
			(const void *)phy);

		return -EINVAL;
	}

	/* The work queue stores a new PHY on the TRX before the next operation */
	data->phy = phy;
	data->cfg_frequency_hz = (uint32_t)frequency;
	data->cfg_tx_power_dbm = tx_power;
	data->cfg_max_packet_len = max_len;

	return 0;
}

static int basic_radio_cc14xx_config_impl(const struct device *dev,
					  const struct basic_radio_config *cfg)
{
	/* The sync word is set by the PHY: BASIC_RADIO_CFG_SYNC_WORD is not supported */
	static const uint32_t supported_cfg_flags = BASIC_RADIO_CFG_FREQUENCY |
						    BASIC_RADIO_CFG_TX_POWER |
						    BASIC_RADIO_CFG_MAX_PACKET_LEN;
	struct basic_radio_cc14xx_data *data = dev->data;
	int ret;

	if ((cfg->flags & ~supported_cfg_flags) != 0U) {
		return -ENOTSUP;
	}

	/* Own the radio, so no operation reads the PHY while it is checked and changed */
	if (!atomic_cas(&data->state, RADIO_STATE_IDLE, RADIO_STATE_CONFIG)) {
		return -EBUSY;
	}

	ret = config_apply(data, cfg);

	atomic_set(&data->state, RADIO_STATE_IDLE);

	return ret;
}

/* Driver API: Get Caps */
static int basic_radio_cc14xx_get_caps(const struct device *dev, struct basic_radio_caps *caps)
{
	const struct basic_radio_cc14xx_data *data = dev->data;
	const struct basic_radio_cc14xx_phy *phy = data->phy;
	int8_t min_dbm;
	int8_t max_dbm;

	if (phy == NULL) {
		return -ENODEV;
	}

	power_range_get(phy, &min_dbm, &max_dbm);

	/* Retune time not characterized for the TRX: reported as 0 */
	*caps = (struct basic_radio_caps){
		.flags = BASIC_RADIO_CAP_TONE | BASIC_RADIO_CAP_STOP_GRACEFUL,
		.freq_min = phy->frequency_min,
		.freq_max = phy->frequency_max,
		.freq_resolution_millihz = FREQ_STEP_HZ * 1000U,
		.tx_power_min_dbm = min_dbm,
		.tx_power_max_dbm = max_dbm,
	};

	return 0;
}

/* Driver API: Send */

/* Check a packet against the active PHY and queue it; the caller owns the radio */
static int send_start(struct basic_radio_cc14xx_data *data, const uint8_t *buf, uint16_t len,
		      const struct basic_radio_tx_params *params, uint32_t flags)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;

	if (phy == NULL) {
		return -ENODEV;
	}

	if (len > data->cfg_max_packet_len) {
		return -EINVAL;
	}

	uint64_t frequency = data->cfg_frequency_hz;
	int8_t tx_power_dbm = data->cfg_tx_power_dbm;

	if ((flags & BASIC_RADIO_TX_FLAG_FREQUENCY) != 0U) {
		frequency = params->frequency_hz;
	}

	if ((flags & BASIC_RADIO_TX_FLAG_POWER) != 0U) {
		tx_power_dbm = params->tx_power_dbm;
	}

	if (!frequency_is_valid(phy, frequency) || !tx_power_is_valid(phy, tx_power_dbm)) {
		return -EINVAL;
	}

	frame_tx_hdr_set(phy->frame, tx_buf, len);
	memcpy(&tx_buf[frame_hdr_len(phy->frame)], buf, len);

	data->tx_len = len;
	data->op_frequency_hz = (uint32_t)frequency;
	data->op_tx_power_dbm = tx_power_dbm;

	return op_queue(data);
}

static int basic_radio_cc14xx_send_async(const struct device *dev, const uint8_t *buf,
					 uint16_t len, const struct basic_radio_tx_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	static const uint32_t supported_tx_flags =
		BASIC_RADIO_TX_FLAG_FREQUENCY | BASIC_RADIO_TX_FLAG_POWER;
	struct basic_radio_cc14xx_data *data = dev->data;
	uint32_t flags = (params != NULL) ? params->flags : 0U;
	int ret;

	if ((len == 0U) || (buf == NULL) || (cb == NULL)) {
		return -EINVAL;
	}

	if ((flags & ~supported_tx_flags) != 0U) {
		return -ENOTSUP;
	}

	/* Own the radio before reading its state, so a PHY change cannot come in between */
	if (!op_own(data, RADIO_STATE_TX_ACTIVE, cb, user_data)) {
		return -EBUSY;
	}

	ret = send_start(data, buf, len, params, flags);

	if (ret != 0) {
		atomic_set(&data->state, RADIO_STATE_IDLE);
	}

	return ret;
}

/* Driver API: Receive */

/* Check a reception against the active PHY and queue it; the caller owns the radio */
static int recv_start(struct basic_radio_cc14xx_data *data,
		      const struct basic_radio_rx_params *params, uint32_t flags)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;

	if (phy == NULL) {
		return -ENODEV;
	}

	uint64_t frequency = data->cfg_frequency_hz;
	uint16_t max_len = data->cfg_max_packet_len;

	if ((flags & BASIC_RADIO_RX_FLAG_FREQUENCY) != 0U) {
		frequency = params->frequency_hz;
	}

	if ((flags & BASIC_RADIO_RX_FLAG_MAX_LEN) != 0U) {
		max_len = params->max_packet_len;
	}

	if (!frequency_is_valid(phy, frequency)) {
		return -EINVAL;
	}

	if ((max_len == 0U) || (max_len > frame_max_len(phy->frame))) {
		return -EINVAL;
	}

	/* The TRX has no length limit: longer packets are dropped when they come in */
	data->op_frequency_hz = (uint32_t)frequency;
	data->op_max_len = max_len;
	data->rx_one_shot = ((flags & BASIC_RADIO_RX_FLAG_ONE_SHOT) != 0U);
	data->rx_discard = ((flags & BASIC_RADIO_RX_FLAG_DISCARD_PAYL) != 0U);

	return op_queue(data);
}

static int basic_radio_cc14xx_recv_async(const struct device *dev,
					 const struct basic_radio_rx_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	static const uint32_t supported_rx_flags =
		BASIC_RADIO_RX_FLAG_ONE_SHOT | BASIC_RADIO_RX_FLAG_DISCARD_PAYL |
		BASIC_RADIO_RX_FLAG_FREQUENCY | BASIC_RADIO_RX_FLAG_MAX_LEN;
	struct basic_radio_cc14xx_data *data = dev->data;
	uint32_t flags = (params != NULL) ? params->flags : 0U;
	int ret;

	if (cb == NULL) {
		return -EINVAL;
	}

	if ((flags & ~supported_rx_flags) != 0U) {
		return -ENOTSUP;
	}

	/* Own the radio before reading its state, so a PHY change cannot come in between */
	if (!op_own(data, RADIO_STATE_RX_ACTIVE, cb, user_data)) {
		return -EBUSY;
	}

	ret = recv_start(data, params, flags);

	if (ret != 0) {
		atomic_set(&data->state, RADIO_STATE_IDLE);
	}

	return ret;
}

/* Driver API: Stop */
static int basic_radio_cc14xx_stop(const struct device *dev, enum basic_radio_stop_mode mode)
{
	struct basic_radio_cc14xx_data *data = dev->data;
	TRX_Command_StopType stop_type;
	bool is_trx_stop = false;
	int ret;

	switch (mode) {
	case BASIC_RADIO_STOP_DESCHEDULE:
		stop_type = TRX_Command_StopType_DescheduleOnly;
		break;

	case BASIC_RADIO_STOP_GRACEFUL:
		stop_type = TRX_Command_StopType_Graceful;
		break;

	case BASIC_RADIO_STOP_ABORT:
		stop_type = TRX_Command_StopType_Hard;
		break;

	default:
		return -EINVAL;
	}

	/* The operation ends in the TRX callback; keep it from ending during the checks */
	unsigned int key = irq_lock();
	enum radio_state state = (enum radio_state)atomic_get(&data->state);

	if ((state != RADIO_STATE_TX_ACTIVE) && (state != RADIO_STATE_RX_ACTIVE) &&
	    (state != RADIO_STATE_TONE_ACTIVE)) {
		ret = -EALREADY;
	} else if (atomic_cas(&data->phase, OP_PHASE_SETUP, OP_PHASE_CANCELED)) {
		/* Not on the TRX yet: the work queue reports the end */
		ret = 0;
	} else if (atomic_get(&data->phase) != OP_PHASE_RUNNING) {
		ret = -EALREADY;
	} else if (stop_type == TRX_Command_StopType_DescheduleOnly) {
		/* Commands start as soon as they are submitted */
		ret = -EBUSY;
	} else {
		atomic_set(&data->stop_type, stop_type);
		atomic_set(&data->stop_seq, atomic_get(&data->op_seq));
		is_trx_stop = true;
		ret = 0;
	}

	irq_unlock(key);

	/* Host requests run on the work queue; the final event follows the command status */
	if (is_trx_stop) {
		(void)k_work_submit_to_queue(&workq, &data->stop_work);
	}

	return ret;
}

/* Driver API: Tone */

/* Check a tone against the active PHY and queue it; the caller owns the radio */
static int tone_start(struct basic_radio_cc14xx_data *data,
		      const struct basic_radio_tone_params *params)
{
	const struct basic_radio_cc14xx_phy *phy = data->phy;

	if (phy == NULL) {
		return -ENODEV;
	}

	uint64_t frequency = ((params->flags & BASIC_RADIO_TONE_FLAG_FREQUENCY) != 0U)
				     ? params->frequency_hz
				     : data->cfg_frequency_hz;
	int8_t tx_power_dbm = ((params->flags & BASIC_RADIO_TONE_FLAG_POWER) != 0U)
				      ? params->tx_power_dbm
				      : data->cfg_tx_power_dbm;

	if (!frequency_is_valid(phy, frequency) || !tx_power_is_valid(phy, tx_power_dbm)) {
		return -EINVAL;
	}

	data->op_frequency_hz = (uint32_t)frequency;
	data->op_tx_power_dbm = tx_power_dbm;
	data->tone_duration_us = params->duration_us;

	return op_queue(data);
}

static int basic_radio_cc14xx_tone_async(const struct device *dev,
					 const struct basic_radio_tone_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	static const uint32_t supported_tone_flags =
		BASIC_RADIO_TONE_FLAG_FREQUENCY | BASIC_RADIO_TONE_FLAG_POWER;
	struct basic_radio_cc14xx_data *data = dev->data;
	int ret;

	if ((params == NULL) || (cb == NULL)) {
		return -EINVAL;
	}

	if ((params->flags & ~supported_tone_flags) != 0U) {
		return -ENOTSUP;
	}

	/* The tone timer takes a signed 64-bit tick count */
	if (params->duration_us > (uint64_t)INT64_MAX / CONFIG_SYS_CLOCK_TICKS_PER_SEC) {
		return -EINVAL;
	}

	/* Own the radio before reading its state, so a PHY change cannot come in between */
	if (!op_own(data, RADIO_STATE_TONE_ACTIVE, cb, user_data)) {
		return -EBUSY;
	}

	ret = tone_start(data, params);

	if (ret != 0) {
		atomic_set(&data->state, RADIO_STATE_IDLE);
	}

	return ret;
}

/* Driver API: Standard PHY. The standard profiles are 2.4 GHz PHYs; the TRX is sub-GHz */
static int basic_radio_cc14xx_phy_get_std(const struct device *dev, enum basic_radio_std_phy id,
					  const struct basic_radio_phy **phy)
{
	ARG_UNUSED(dev);

	if ((uint32_t)id >= (uint32_t)BASIC_RADIO_STD_PHY_COUNT) {
		return -EINVAL;
	}

#if defined(CONFIG_BASIC_RADIO_CC14XX_PHY_CATALOG)
	const struct basic_radio_cc14xx_phy *std_phy = basic_radio_cc14xx_std_phys[id];

	if (std_phy != NULL) {
		*phy = BASIC_RADIO_CC14XX_PHY(*std_phy);

		return 0;
	}
#else
	ARG_UNUSED(phy);
#endif

	return -ENOTSUP;
}

/* Driver API: External Function */
static int basic_radio_cc14xx_ext_ctl(const struct device *dev, uint32_t cmd, void *arg,
				      size_t arg_sz)
{
	const struct basic_radio_cc14xx_data *data = dev->data;

	if (cmd != TI_CC14XX_EXT_GET_STATS) {
		return -ENOTSUP;
	}

	if ((arg == NULL) || (arg_sz != sizeof(struct ti_cc14xx_ext_stats))) {
		return -EINVAL;
	}

	struct ti_cc14xx_ext_stats *stats = arg;

	/* The counters are written from the TRX callback; copy them as one set */
	unsigned int key = irq_lock();

	*stats = (struct ti_cc14xx_ext_stats){
		.rx_ok = data->rx_ok_count,
		.rx_dropped = data->rx_dropped_count,
		.tx_ok = data->tx_ok_count,
		.tx_err = data->tx_err_count,
	};

	irq_unlock(key);

	return 0;
}

/* Driver API: Init */
static int basic_radio_cc14xx_init(const struct device *dev)
{
	const struct basic_radio_cc14xx_config *cfg = dev->config;
	struct basic_radio_cc14xx_data *data = dev->data;
	const struct basic_radio_cc14xx_phy *default_phy = DEFAULT_PHY;
	int ret;

	data->dev = dev;
	atomic_set(&data->state, RADIO_STATE_IDLE);
	atomic_set(&data->phase, OP_PHASE_NONE);
	k_sem_init(&data->step_sem, 0, 1);
	k_work_init(&data->op_work, op_work_handler);
	k_work_init(&data->stop_work, stop_work_handler);
	k_work_init(&data->recover_work, recover_work_handler);
	k_work_init_delayable(&data->tone_timer, tone_timer_handler);
	k_work_init_delayable(&data->watchdog, watchdog_handler);

	if (!device_is_ready(cfg->trx_dev)) {
		LOG_ERR("TRX SPI device not ready");

		return -ENODEV;
	}

	data->phy = default_phy;
	data->cfg_max_packet_len =
		(default_phy != NULL) ? frame_max_len(default_phy->frame) : MAX_PACKET_LEN;

	ret = trx_open(data);

	if (ret != 0) {
		return ret;
	}

	/* Default PHY and its default runtime parameters, stored now to find a bad TRX at boot */
	if (default_phy != NULL) {
		data->cfg_frequency_hz = default_phy->frequency;
		data->cfg_tx_power_dbm = default_phy->tx_power;

		ret = phy_sync(data);

		if (ret != 0) {
			LOG_ERR("default PHY %p failed: %d", (const void *)default_phy, ret);

			return ret;
		}
	}

	/* Started last: its recovery work must not run while init uses the TRX */
	k_work_queue_start(&workq, workq_stack, K_KERNEL_STACK_SIZEOF(workq_stack),
			   CONFIG_BASIC_RADIO_CC14XX_WORKQ_PRIORITY, NULL);
	k_thread_name_set(&workq.thread, "basic_radio_cc14xx");

	return 0;
}

static DEVICE_API(basic_radio, basic_radio_cc14xx_api) = {
	/* Main Functions */
	.config = basic_radio_cc14xx_config_impl,
	.send_async = basic_radio_cc14xx_send_async,
	.recv_async = basic_radio_cc14xx_recv_async,
	.tone_async = basic_radio_cc14xx_tone_async,
	.stop = basic_radio_cc14xx_stop,
	/* Optional Functions */
	.get_caps = basic_radio_cc14xx_get_caps,
	.phy_get_std = basic_radio_cc14xx_phy_get_std,
	/* Vendor-Specific */
	.ext_ctl = basic_radio_cc14xx_ext_ctl,
};

#define TRX_NODE DT_INST_PHANDLE(INST, trx_dev)

static const struct basic_radio_cc14xx_config basic_radio_cc14xx_config_0 = {
	.trx_dev = DEVICE_DT_GET(TRX_NODE),
	.spi_bitrate = DT_PROP(TRX_NODE, spi_max_frequency),
	.dio2 = DT_INST_PROP(INST, dio2_function),
	.dio3 = DT_INST_PROP(INST, dio3_function),
};

static struct basic_radio_cc14xx_data basic_radio_cc14xx_data_0;

DEVICE_DT_INST_DEFINE(INST, basic_radio_cc14xx_init, NULL, &basic_radio_cc14xx_data_0,
		      &basic_radio_cc14xx_config_0, POST_KERNEL, CONFIG_BASIC_RADIO_INIT_PRIORITY,
		      &basic_radio_cc14xx_api);
