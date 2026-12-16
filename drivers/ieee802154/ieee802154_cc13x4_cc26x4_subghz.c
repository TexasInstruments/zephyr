/*
 * Copyright (c) 2019 Brett Witherspoon
 * Copyright (c) 2020 Friedt Professional Engineering Services, Inc
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * CC1354P10 Sub-1 GHz IEEE 802.15.4 driver (915 MHz, channels 1..10), written for OpenThread.
 *
 * The PHY is driven with the same RF core IEEE commands as the 2.4 GHz driver
 * (ieee802154_cc13x4_cc26x4.c), using the TI MCE patch. What differs:
 *   - the frequency comes from CMD_FS, CMD_IEEE_RX.channel stays 0. CMD_FS is run before the
 *     RX command is scheduled and its frequency is kept up to date, because the RF driver
 *     repeats it at every power-up.
 *   - the PHR has two bytes and the RF core does not store the FCS in the RX entries. The
 *     length comes from the entry and the FCS is added for the network stack.
 *   - CMD_IEEE_RX_ACK does not work. TX is CMD_IEEE_CSMA -> CMD_IEEE_TX and the ACK of the
 *     frame arrives in the RX queue, where the RF callback picks it up.
 *   - the MCE patch does not raise RF_EventTXAck.
 *
 * Behaviour shared with the 2.4 GHz driver:
 *   - RX is a background CMD_IEEE_RX. Immediate ACKs are sent by the RF core (autoAckEn)
 *     and the frame pending bit comes from the source match tables.
 *   - One TX attempt per call. Errors follow the convention used by the OpenThread platform:
 *     -EBUSY channel access failure, -ENOMSG no ACK, -EIO anything else.
 *   - Received frames are handed to the network stack from a work item.
 */

#define DT_DRV_COMPAT ti_cc13x4_cc26x4_ieee802154_subghz

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(ieee802154_cc13x4_cc26x4_subghz, CONFIG_IEEE802154_DRIVER_LOG_LEVEL);

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/net/ieee802154.h>
#include <zephyr/net/ieee802154_radio.h>
#include <zephyr/net/net_pkt.h>
#if defined(CONFIG_NET_L2_OPENTHREAD)
#include <zephyr/net/openthread.h>
#endif
#include <zephyr/random/random.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/sys_io.h>

#include <driverlib/rf_common_cmd.h>
#include <driverlib/rf_data_entry.h>
#include <driverlib/rf_ieee_cmd.h>
#include <driverlib/rf_ieee_mailbox.h>
#include <driverlib/rf_mailbox.h>
#include <driverlib/rfc.h>
#include <inc/hw_ccfg.h>
#include <inc/hw_fcfg1.h>
#include <ti/drivers/rf/RF.h>

#include "ieee802154_cc13x4_cc26x4_subghz.h"
#include "radio_config_cc13x4_cc26x4_subghz_ieee.h"

/* OT_RADIO_RSSI_INVALID */
#define OT_RSSI_INVALID 127

/* The RF command handle wraps at 4096 and the RF driver stalls (Zephyr issue #29418) */
#define TX_CMD_HANDLE_LIMIT (BIT(12) - 5)

static struct ieee802154_cc13x4_cc26x4_subghz_data ieee802154_cc13x4_cc26x4_subghz_dev_data;

static void cmd_ieee_rx_callback(RF_Handle handle, RF_CmdHandle ch, RF_EventMask events);

static inline bool rx_running(const struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	return data->rx_cmd_handle >= 0;
}

static int flush_radio(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	RF_Stat status;

	status = RF_flushCmd(data->rf_handle, RF_CMDHANDLE_FLUSH_ALL, 0);

	if (status == RF_StatCmdDoneSuccess || status == RF_StatSuccess ||
	    status == RF_StatRadioInactiveError || status == RF_StatInvalidParamsError) {
		return 0;
	}

	LOG_ERR("RF_flushCmd failed: %d", status);
	return -EIO;
}

/* Must be called with data->lock held (or from the RX callback for re-scheduling). */
static int schedule_rx(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	RF_ScheduleCmdParams params;
	RF_CmdHandle handle;

	if (rx_running(data)) {
		return 0;
	}

	data->cmd_ieee_rx.status = IDLE;
	/* the frequency is set by CMD_FS, 0 means "keep the synthesizer frequency" */
	data->cmd_ieee_rx.channel = 0;
	data->cmd_ieee_rx.startTrigger.triggerType = TRIG_NOW;
	data->cmd_ieee_rx.startTrigger.pastTrig = 1;
	data->cmd_ieee_rx.endTrigger.triggerType = TRIG_NEVER;
	data->cmd_ieee_rx.condition.rule = COND_NEVER;
	data->cmd_ieee_rx.pNextOp = NULL;

	/*
	 * CMD_IEEE_RX is a background operation. RF_scheduleCmd() lets the RF scheduler
	 * preempt it for a foreground CSMA/TX chain; it is re-submitted from the callback.
	 */
	RF_ScheduleCmdParams_init(&params);
	params.allowDelay = RF_AllowDelayAny;

	handle = RF_scheduleCmd(
		data->rf_handle, (RF_Op *)&data->cmd_ieee_rx, &params, cmd_ieee_rx_callback,
		RF_EventRxEntryDone | RF_EventRxBufFull | RF_EventRxCtrl | RF_EventCmdPreempted |
			RF_EventLastCmdDone | RF_EventCmdCancelled | RF_EventCmdAborted |
			RF_EventCmdStopped | RF_EventInternalError);
	if (handle < 0) {
		LOG_ERR("RF_scheduleCmd(RX) failed: %d", handle);
		data->rx_cmd_handle = RF_ALLOC_ERROR;
		return -EIO;
	}

	data->rx_cmd_handle = handle;
	return 0;
}

/*
 * Program the synthesizer for the current channel. Must be called with no RF command
 * running and with data->lock held. The command stays in data->cmd_fs because the RF driver
 * repeats the last CMD_FS every time it powers the radio up.
 */
static int tune_frequency(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	RF_EventMask reason;

	data->cmd_fs.status = IDLE;
	data->cmd_fs.pNextOp = NULL;
	data->cmd_fs.condition.rule = COND_NEVER;
	data->cmd_fs.startTrigger.triggerType = TRIG_NOW;
	data->cmd_fs.startTrigger.pastTrig = 1;
	data->cmd_fs.synthConf.bTxMode = false;
	data->cmd_fs.frequency = CC13X4_SUBGHZ_CHANNEL_TO_FREQ_MHZ(data->channel);
	data->cmd_fs.fractFreq = 0;

	reason = RF_runCmd(data->rf_handle, (RF_Op *)&data->cmd_fs, RF_PriorityNormal, NULL, 0);
	if (reason != RF_EventLastCmdDone) {
		LOG_ERR("CMD_FS(%u MHz) failed: 0x%" PRIx64 " status=0x%x",
			(unsigned int)data->cmd_fs.frequency, reason, data->cmd_fs.status);
		return -EIO;
	}

	return 0;
}

/* Tune and start the background RX command. Must be called with no RF command running. */
static int start_rx(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	int ret = tune_frequency(data);

	return ret ? ret : schedule_rx(data);
}

/* Stop RX and start it again so that changed RX command fields take effect. */
static int restart_rx(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{

	int ret;

	data->rx_cmd_handle = RF_ALLOC_ERROR;

	ret = flush_radio(data);
	if (ret) {
		return ret;
	}

	return data->is_up ? start_rx(data) : 0;
}

/* Push the frame filter settings of cmd_ieee_rx to a running RX command. */
static int apply_rx_filter(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	RF_Stat status;

	if (!rx_running(data)) {
		/* picked up when RX is scheduled */
		return 0;
	}

	data->cmd_ieee_mod_filt.commandNo = CMD_IEEE_MOD_FILT;
	memcpy((void *)&data->cmd_ieee_mod_filt.newFrameFiltOpt,
	       (void *)&data->cmd_ieee_rx.frameFiltOpt,
	       sizeof(data->cmd_ieee_mod_filt.newFrameFiltOpt));
	memcpy((void *)&data->cmd_ieee_mod_filt.newFrameTypes,
	       (void *)&data->cmd_ieee_rx.frameTypes,
	       sizeof(data->cmd_ieee_mod_filt.newFrameTypes));

	status = RF_runImmediateCmd(data->rf_handle, (uint32_t *)&data->cmd_ieee_mod_filt);
	if (status != RF_StatCmdDoneSuccess) {
		LOG_ERR("CMD_IEEE_MOD_FILT failed: %d", status);
		return -EIO;
	}

	return 0;
}

static void set_frame_types(struct ieee802154_cc13x4_cc26x4_subghz_data *data, bool promiscuous)
{
	data->cmd_ieee_rx.frameTypes.bAcceptFt0Beacon = 1;
	data->cmd_ieee_rx.frameTypes.bAcceptFt1Data = 1;
	data->cmd_ieee_rx.frameTypes.bAcceptFt2Ack = 1;
	data->cmd_ieee_rx.frameTypes.bAcceptFt3MacCmd = 1;
	data->cmd_ieee_rx.frameTypes.bAcceptFt4Reserved = promiscuous ? 1 : 0;
	data->cmd_ieee_rx.frameTypes.bAcceptFt5Reserved = promiscuous ? 1 : 0;
	data->cmd_ieee_rx.frameTypes.bAcceptFt6Reserved = promiscuous ? 1 : 0;
	data->cmd_ieee_rx.frameTypes.bAcceptFt7Reserved = promiscuous ? 1 : 0;
}

/* ------------------------------------------------------------------------- */
/* RX path                                                                   */
/* ------------------------------------------------------------------------- */

static bool rx_src_match_pending(struct ieee802154_cc13x4_cc26x4_subghz_data *data,
				 const uint8_t *psdu, uint8_t src_idx)
{
	if (src_idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
		return false;
	}

	/* Bit 14 of the FCF is set for an extended source address, see IEEE 802.15.4 7.2.1.1.8 */
	if (psdu[1] & 0x40) {
		if (src_idx >= CC13X4_SUBGHZ_SRC_MATCH_EXT_NUM) {
			return false;
		}
		return (data->src_match_ext.srcPendEn[src_idx / 32] & BIT(src_idx % 32)) != 0;
	}

	if (src_idx >= CC13X4_SUBGHZ_SRC_MATCH_SHORT_NUM) {
		return false;
	}
	return (data->src_match_short.srcPendEn[src_idx / 32] & BIT(src_idx % 32)) != 0;
}

/* Called with rx_lock held. The caller marks the entry pending again. */

/* LQI (energy detect, 0..255) from the RSSI in dBm */
static uint8_t cc13x4_subghz_rssi_to_lqi(int8_t rssi)
{
	int32_t ed;

	if (rssi == CC13X4_SUBGHZ_INVALID_RSSI) {
		return 0;
	}

	ed = CLAMP((int32_t)rssi, CC13X4_SUBGHZ_ED_MIN_DBM, CC13X4_SUBGHZ_ED_MAX_DBM);
	return (uint8_t)((255 * (ed - CC13X4_SUBGHZ_ED_MIN_DBM)) /
			 (CC13X4_SUBGHZ_ED_MAX_DBM - CC13X4_SUBGHZ_ED_MIN_DBM));
}

static void process_rx_entry(struct ieee802154_cc13x4_cc26x4_subghz_data *data, int idx)
{
	const uint8_t *entry = data->rx_data[idx];
	const uint8_t entry_len = entry[0];
	const uint8_t *psdu = &entry[1];
	uint8_t psdu_len;
	uint8_t corr;
	uint8_t src_idx;
	uint8_t pkt_len;
	int8_t rssi;
	uint8_t lqi;
	struct net_pkt *pkt;
	bool is_ack;

	if (entry_len < CC13X4_SUBGHZ_RX_APPEND_BYTES + CC13X4_SUBGHZ_ACK_LEN_NO_FCS ||
	    entry_len > CC13X4_SUBGHZ_RX_BUF_SIZE - 1U) {
		LOG_WRN("Invalid RX entry length: %u", entry_len);
		return;
	}

	/* [PSDU without FCS][RSSI][corr/CRC][source index][32-bit timestamp] */
	psdu_len = entry_len - CC13X4_SUBGHZ_RX_APPEND_BYTES;
	rssi = (int8_t)entry[1U + psdu_len];
	corr = entry[2U + psdu_len];
	src_idx = entry[3U + psdu_len];

	if (corr & 0x80) {
		/* CRC error, normally flushed by the RF core (bAutoFlushCrc) */
		return;
	}

	lqi = cc13x4_subghz_rssi_to_lqi(rssi);

	is_ack = (psdu[0] & 0x07U) == 0x02U;
	if (is_ack && !data->promiscuous) {
		/* The TX path already got the ACK from the RF callback, see ack_peek() */
		return;
	}

	if (data->iface == NULL) {
		return;
	}

	pkt_len = IS_ENABLED(CONFIG_IEEE802154_L2_PKT_INCL_FCS) ? psdu_len + CC13X4_SUBGHZ_FCS_LEN
								: psdu_len;

	pkt = net_pkt_rx_alloc_with_buffer(data->iface, pkt_len, AF_UNSPEC, 0, K_NO_WAIT);
	if (pkt == NULL) {
		LOG_WRN("Cannot allocate RX packet");
		return;
	}

	if (net_pkt_write(pkt, psdu, psdu_len) != 0) {
		LOG_WRN("Cannot copy RX packet");
		net_pkt_unref(pkt);
		return;
	}

	if (IS_ENABLED(CONFIG_IEEE802154_L2_PKT_INCL_FCS)) {
		/* the RF core does not keep the FCS of these frames: add it */
		uint8_t fcs[CC13X4_SUBGHZ_FCS_LEN];

		sys_put_le16(crc16_ccitt(0, psdu, psdu_len), fcs);
		if (net_pkt_write(pkt, fcs, sizeof(fcs)) != 0) {
			LOG_WRN("Cannot copy RX packet");
			net_pkt_unref(pkt);
			return;
		}
	}

	net_pkt_set_ieee802154_lqi(pkt, lqi);
	net_pkt_set_ieee802154_rssi_dbm(
		pkt, rssi == CC13X4_SUBGHZ_INVALID_RSSI ? IEEE802154_MAC_RSSI_DBM_UNDEFINED : rssi);
	net_pkt_set_ieee802154_ack_fpb(pkt, rx_src_match_pending(data, psdu, src_idx));

#if defined(CONFIG_NET_PKT_TIMESTAMP)
	{
		/* The RF core stamps the RAT (4 MHz) at the SHR. The radio time of the OpenThread
		 * platform is the k_uptime clock (no get_time()), so move the stamp by the age of
		 * the frame.
		 */
		uint32_t age_rat = RF_getCurrentTime() - sys_get_le32(&entry[1U + psdu_len + 3U]);
		int64_t now_ns = k_ticks_to_ns_floor64(k_uptime_ticks());

		net_pkt_set_timestamp_ns(pkt,
					 now_ns - (int64_t)age_rat * CC13X4_SUBGHZ_RAT_TICK_NS);
	}
#endif

	if (net_recv_data(data->iface, pkt) < 0) {
		LOG_WRN("net_recv_data failed");
		net_pkt_unref(pkt);
	}
}

static void rx_drain(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	int idx = data->rx_read_idx;

	k_mutex_lock(&data->rx_lock, K_FOREVER);

	for (int n = 0; n < CC13X4_SUBGHZ_NUM_RX_BUF; n++) {
		const int cur = idx;

		idx = (idx + 1) % CC13X4_SUBGHZ_NUM_RX_BUF;

		if (data->rx_entry[cur].status == DATA_ENTRY_FINISHED) {
			process_rx_entry(data, cur);
			data->rx_entry[cur].status = DATA_ENTRY_PENDING;
			data->rx_read_idx = idx;
		} else if (data->rx_entry[cur].status == DATA_ENTRY_UNFINISHED) {
			LOG_DBG("RX entry %d unfinished", cur);
			data->rx_entry[cur].status = DATA_ENTRY_PENDING;
		}
	}

	k_mutex_unlock(&data->rx_lock);
}

static void rx_work_handler(struct k_work *work)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data =
		CONTAINER_OF(work, struct ieee802154_cc13x4_cc26x4_subghz_data, rx_work);

	rx_drain(data);
}

/*
 * Look for the ACK of the frame being transmitted in the RX queue. Runs in the RF callback,
 * because transmit() usually runs in the system work queue that drains the RX queue, so it
 * cannot wait for the drain. The entry stays in the queue and is dropped by the drain.
 */
static void ack_peek(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	for (int i = 0; i < CC13X4_SUBGHZ_NUM_RX_BUF; i++) {
		const uint8_t *entry = data->rx_data[i];

		if (data->rx_entry[i].status != DATA_ENTRY_FINISHED ||
		    entry[0] != CC13X4_SUBGHZ_RX_APPEND_BYTES + CC13X4_SUBGHZ_ACK_LEN_NO_FCS) {
			continue;
		}

		/* [len][FCF0][FCF1][seq][RSSI][corr/CRC][source index][timestamp] */
		if ((entry[1] & 0x07U) != 0x02U || entry[3] != data->ack_wait_seq ||
		    (entry[5] & 0x80U)) {
			continue;
		}

		data->ack_fpb = (entry[1] & 0x10U) != 0U;
		data->ack_rssi = (int8_t)entry[4];
		data->ack_lqi = cc13x4_subghz_rssi_to_lqi(data->ack_rssi);
		data->ack_waiting = false;
		k_sem_give(&data->ack_sem);
		return;
	}
}

static void cmd_ieee_rx_callback(RF_Handle handle, RF_CmdHandle ch, RF_EventMask events)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data =
		&ieee802154_cc13x4_cc26x4_subghz_dev_data;

	ARG_UNUSED(handle);

	if (events & RF_EventRxBufFull) {
		LOG_WRN("RX queue full - draining");
		k_work_submit(&data->rx_work);
	}

	if (events & RF_EventInternalError) {
		LOG_ERR("RF internal error during RX");
	}

	if (events & RF_EventRxEntryDone) {
		if (data->ack_waiting) {
			ack_peek(data);
		}
		k_work_submit(&data->rx_work);
	}

	/*
	 * A foreground TX/CSMA/ED scan operation preempts the background RX.
	 * Re-submit it from here so that it is queued right behind the foreground
	 * command. CmdCancelled/Aborted/Stopped are not preemption: flush and
	 * channel changes cause them on purpose.
	 */
	if (events & RF_EventCmdPreempted) {
		data->rx_cmd_handle = RF_ALLOC_ERROR;
		if (data->is_up && schedule_rx(data) != 0) {
			LOG_ERR("Failed to reschedule RX after preemption");
		}
		return;
	}

	if (events & (RF_EventLastCmdDone | RF_EventCmdCancelled | RF_EventCmdAborted |
		      RF_EventCmdStopped)) {
		if (ch == data->rx_cmd_handle) {
			data->rx_cmd_handle = RF_ALLOC_ERROR;
			if (data->is_up) {
				LOG_WRN("RX command terminated: events=0x%" PRIx64
					" status=0x%x setup=0x%x fs=0x%x",
					events, data->cmd_ieee_rx.status,
					data->cmd_radio_setup_pa.status, data->cmd_fs.status);
			}
		}
	}
}

/* ------------------------------------------------------------------------- */
/* RF client callbacks                                                       */
/* ------------------------------------------------------------------------- */

static void cmd_ieee_tx_callback(RF_Handle handle, RF_CmdHandle ch, RF_EventMask events)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data =
		&ieee802154_cc13x4_cc26x4_subghz_dev_data;

	ARG_UNUSED(handle);

	if (ch >= 0) {
		data->tx_cmd_handle = ch;
	}

	if (events & RF_EventInternalError) {
		LOG_ERR("RF internal error during TX");
	}
}

static void client_error_callback(RF_Handle handle, RF_CmdHandle ch, RF_EventMask events)
{
	ARG_UNUSED(handle);

	/*
	 * The priming CMD_FS with frequency 0 in init cannot lock the synthesizer, so the RF
	 * driver reports RF_ERROR_CMDFS_SYNTH_PROG. That is expected; every real command
	 * programs the synthesizer again.
	 */
	if (ch == RF_ERROR_CMDFS_SYNTH_PROG) {
		LOG_DBG("RF CMD_FS synthesizer programming error (ignored)");
		return;
	}

	LOG_ERR("RF client error: 0x%" PRIx64 " ch=%d", events, (int)ch);
}

static void client_event_callback(RF_Handle handle, RF_ClientEvent event, void *arg)
{
	ARG_UNUSED(handle);
	LOG_DBG("RF client event: %d arg: %p", event, arg);
}

/* ------------------------------------------------------------------------- */
/* IEEE 802.15.4 radio API                                                   */
/* ------------------------------------------------------------------------- */

static enum ieee802154_hw_caps
ieee802154_cc13x4_cc26x4_subghz_get_capabilities(const struct device *dev)
{
	ARG_UNUSED(dev);

	return IEEE802154_HW_FCS | IEEE802154_HW_FILTER | IEEE802154_HW_PROMISC |
	       IEEE802154_HW_CSMA | IEEE802154_HW_TX_RX_ACK | IEEE802154_HW_RX_TX_ACK |
	       IEEE802154_HW_ENERGY_SCAN | IEEE802154_HW_RETRANSMISSION | IEEE802154_HW_TXTIME;
}

static int ieee802154_cc13x4_cc26x4_subghz_cca(const struct device *dev)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	RF_Stat status;
	int ret;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (!rx_running(data)) {
		ret = -EIO;
		goto out;
	}

	data->cmd_ieee_cca_req.commandNo = CMD_IEEE_CCA_REQ;
	status = RF_runImmediateCmd(data->rf_handle, (uint32_t *)&data->cmd_ieee_cca_req);
	if (status != RF_StatCmdDoneSuccess) {
		LOG_ERR("CMD_IEEE_CCA_REQ failed: %d", status);
		ret = -EIO;
		goto out;
	}

	switch (data->cmd_ieee_cca_req.ccaInfo.ccaState) {
	case 0: /* idle */
		ret = 0;
		break;
	case 1: /* busy */
		ret = -EBUSY;
		break;
	default:
		ret = -EIO;
		break;
	}

out:
	k_mutex_unlock(&data->lock);
	return ret;
}

static int ieee802154_cc13x4_cc26x4_subghz_set_channel(const struct device *dev, uint16_t channel)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	int ret = 0;

	if (channel < CC13X4_SUBGHZ_CHANNEL_MIN || channel > CC13X4_SUBGHZ_CHANNEL_MAX) {
		return channel < CC13X4_SUBGHZ_CHANNEL_MIN ? -ENOTSUP : -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);

	/* OpenThread sets the channel before every transmission: keep it cheap */
	if (channel != data->channel) {
		data->channel = channel;
		if (data->is_up) {
			ret = restart_rx(data);
		}
	}

	k_mutex_unlock(&data->lock);
	return ret;
}

static int ieee802154_cc13x4_cc26x4_subghz_filter(const struct device *dev, bool set,
						  enum ieee802154_filter_type type,
						  const struct ieee802154_filter *filter)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	int ret = 0;

	if (!set || filter == NULL) {
		return -ENOTSUP;
	}

	k_mutex_lock(&data->lock, K_FOREVER);

	switch (type) {
	case IEEE802154_FILTER_TYPE_IEEE_ADDR:
		memcpy((uint8_t *)&data->cmd_ieee_rx.localExtAddr, filter->ieee_addr,
		       sizeof(data->cmd_ieee_rx.localExtAddr));
		break;
	case IEEE802154_FILTER_TYPE_SHORT_ADDR:
		data->cmd_ieee_rx.localShortAddr = filter->short_addr;
		break;
	case IEEE802154_FILTER_TYPE_PAN_ID:
		data->cmd_ieee_rx.localPanID = filter->pan_id;
		break;
	default:
		ret = -ENOTSUP;
		goto out;
	}

	/* The address fields are only read when the RX command starts */
	if (data->is_up) {
		ret = restart_rx(data);
	}

out:
	k_mutex_unlock(&data->lock);
	return ret;
}

static int ieee802154_cc13x4_cc26x4_subghz_set_txpower(const struct device *dev, int16_t dbm)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	RF_TxPowerTable_Value val;
	RF_Stat stat;

	/* Look up the requested dBm in the Sub-1 GHz PA table */
	val = RF_TxPowerTable_findValue(txPowerTable_cc13x4_subghz_ieee, dbm);
	if (val.rawValue == RF_TxPowerTable_INVALID_VALUE) {
		LOG_ERR("set_txpower: %d dBm not in table", dbm);
		return -EINVAL;
	}

	/*
	 * RF_setTxPower() updates pRegOverrideTxStd[0] in the setup command and
	 * re-runs the setup command immediately so the new power takes effect on
	 * the next TX.  This works now that pRegOverrideTxStd is non-NULL.
	 */
	stat = RF_setTxPower(data->rf_handle, val);
	if (stat != RF_StatSuccess) {
		LOG_ERR("set_txpower: RF_setTxPower() failed (stat=%d)", stat);
		return -EIO;
	}

	LOG_DBG("set_txpower: %d dBm (raw=0x%05x)", dbm, val.rawValue);
	return 0;
}

static void build_and_handle_ack(struct ieee802154_cc13x4_cc26x4_subghz_data *data, uint8_t seq)
{
	const bool incl_fcs = IS_ENABLED(CONFIG_IEEE802154_L2_PKT_INCL_FCS);
	const uint8_t len = CC13X4_SUBGHZ_ACK_LEN_NO_FCS + (incl_fcs ? CC13X4_SUBGHZ_FCS_LEN : 0U);
	uint8_t ack[CC13X4_SUBGHZ_ACK_LEN_NO_FCS + CC13X4_SUBGHZ_FCS_LEN];
	struct net_pkt *ack_pkt;

	if (data->iface == NULL) {
		return;
	}

	/* Rebuild the immediate ACK from what ack_peek() saw */
	ack[0] = 0x02 | (data->ack_fpb ? 0x10 : 0x00);
	ack[1] = 0x00;
	ack[2] = seq;
	if (incl_fcs) {
		sys_put_le16(crc16_ccitt(0, ack, CC13X4_SUBGHZ_ACK_LEN_NO_FCS),
			     &ack[CC13X4_SUBGHZ_ACK_LEN_NO_FCS]);
	}

	ack_pkt = net_pkt_rx_alloc_with_buffer(data->iface, len, AF_UNSPEC, 0, K_NO_WAIT);
	if (ack_pkt == NULL) {
		LOG_WRN("Cannot allocate ACK packet");
		return;
	}

	if (net_pkt_write(ack_pkt, ack, len) != 0) {
		net_pkt_unref(ack_pkt);
		return;
	}

	/* the handler reads the ACK back from the start */
	net_pkt_cursor_init(ack_pkt);

	net_pkt_set_ieee802154_lqi(ack_pkt, data->ack_lqi);
	net_pkt_set_ieee802154_rssi_dbm(ack_pkt, data->ack_rssi == CC13X4_SUBGHZ_INVALID_RSSI
							 ? OT_RSSI_INVALID
							 : data->ack_rssi);

	if (IS_ENABLED(CONFIG_NET_L2_OPENTHREAD) || IS_ENABLED(CONFIG_NET_L2_IEEE802154)) {
		if (ieee802154_handle_ack(data->iface, ack_pkt) != NET_OK) {
			LOG_DBG("ACK packet not handled - releasing");
		}
	}

	net_pkt_unref(ack_pkt);
}

/* See IEEE 802.15.4 section 6.2.5.1 and TRM section 25.5.4.3 */
static int ieee802154_cc13x4_cc26x4_subghz_tx(const struct device *dev,
					      enum ieee802154_tx_mode mode, struct net_pkt *pkt,
					      struct net_buf *frag)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	const bool timed =
		mode == IEEE802154_TX_MODE_TXTIME || mode == IEEE802154_TX_MODE_TXTIME_CCA;
	/* A timed transmission with CCA does a single CCA (no backoff) at the requested time */
	const bool csma =
		mode == IEEE802154_TX_MODE_CSMA_CA || mode == IEEE802154_TX_MODE_TXTIME_CCA;
	RF_ScheduleCmdParams params;
	RF_EventMask reason;
	RF_Op *first_op;
	bool ack;
	uint8_t seq;
	int ret;

	if (mode != IEEE802154_TX_MODE_CSMA_CA && mode != IEEE802154_TX_MODE_DIRECT && !timed) {
		LOG_ERR("TX mode %d not supported", mode);
		return -ENOTSUP;
	}

	/* the RF core appends the 2-octet FCS */
	if (frag == NULL || frag->len < 3U || frag->len > IEEE802154_MAX_PHY_PACKET_SIZE - 2U) {
		return -EINVAL;
	}

	ack = ieee802154_is_ar_flag_set(frag);
	seq = frag->data[2];

	k_mutex_lock(&data->lock, K_FOREVER);

	if (!data->is_up || !rx_running(data)) {
		/* the RX command must be running, it carries the frequency and receives the ACK */
		ret = -EIO;
		goto out;
	}

	if (data->tx_cmd_handle >= TX_CMD_HANDLE_LIMIT) {
		ret = restart_rx(data);
		if (ret) {
			goto out;
		}
		data->tx_cmd_handle = RF_ALLOC_ERROR;
	}

	/* Command chain: [CSMA ->] TX. The ACK is picked up from the RX queue. */
	data->cmd_ieee_tx.status = IDLE;
	data->cmd_ieee_tx.startTime = 0;
	data->cmd_ieee_tx.startTrigger.triggerType = TRIG_NOW;
	data->cmd_ieee_tx.startTrigger.pastTrig = 1;
	data->cmd_ieee_tx.payloadLen = frag->len;
	data->cmd_ieee_tx.pPayload = frag->data;
	data->cmd_ieee_tx.txOpt.bIncludePhyHdr = 0;
	data->cmd_ieee_tx.txOpt.bIncludeCrc = 0;
	data->cmd_ieee_tx.txOpt.payloadLenMsb = 0;

	data->cmd_ieee_tx.pNextOp = NULL;
	data->cmd_ieee_tx.condition.rule = COND_NEVER;

	/* Arm the ACK detection of the RX callback before the frame goes out */
	k_sem_reset(&data->ack_sem);
	data->ack_wait_seq = seq;
	data->ack_rssi = CC13X4_SUBGHZ_INVALID_RSSI;
	data->ack_lqi = 0;
	data->ack_fpb = false;
	data->ack_waiting = ack;

	if (csma) {
		data->cmd_ieee_csma.status = IDLE;
		data->cmd_ieee_csma.pNextOp = (RF_Op *)&data->cmd_ieee_tx;
		data->cmd_ieee_csma.startTime = 0;
		data->cmd_ieee_csma.startTrigger.triggerType = TRIG_NOW;
		data->cmd_ieee_csma.startTrigger.pastTrig = 1;
		data->cmd_ieee_csma.condition.rule = COND_STOP_ON_FALSE;
		data->cmd_ieee_csma.randomState = sys_rand32_get();
		data->cmd_ieee_csma.macMaxBE =
			CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_CSMA_CA_MAX_BE;
		data->cmd_ieee_csma.BE = CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_CSMA_CA_MIN_BE;
		data->cmd_ieee_csma.macMaxCSMABackoffs =
			CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_CSMA_CA_MAX_BO;
		data->cmd_ieee_csma.NB = 0;
		data->cmd_ieee_csma.remainingPeriods = 0;
		data->cmd_ieee_csma.csmaConfig.initCW = 1;
		data->cmd_ieee_csma.csmaConfig.bSlotted = 0;
		data->cmd_ieee_csma.csmaConfig.rxOffMode = 0;
		data->cmd_ieee_csma.endTrigger.triggerType = TRIG_NEVER;
		first_op = (RF_Op *)&data->cmd_ieee_csma;
	} else {
		first_op = (RF_Op *)&data->cmd_ieee_tx;
	}

	if (timed) {
		/*
		 * The upper layer gives the start in nanoseconds of the k_uptime based radio time
		 * (see get_time). Convert the distance from "now" to RAT ticks (4 MHz), so the
		 * 32-bit RAT wrap does not matter. A start in the past runs immediately.
		 */
		int64_t now_ns = k_ticks_to_ns_floor64(k_uptime_ticks());
		int64_t delta_ns = (int64_t)net_pkt_timestamp_ns(pkt) - now_ns;

		first_op->startTrigger.triggerType = TRIG_ABSTIME;
		first_op->startTrigger.pastTrig = 1;
		first_op->startTime =
			RF_getCurrentTime() + (uint32_t)(delta_ns > 0 ? (delta_ns / 1000) * 4 : 0);

		if (csma) {
			data->cmd_ieee_csma.BE = 0;
			data->cmd_ieee_csma.macMaxBE = 0;
			data->cmd_ieee_csma.macMaxCSMABackoffs = 0;
		}
	}

	RF_ScheduleCmdParams_init(&params);
	params.allowDelay = RF_AllowDelayAny;

	if (data->event_cb != NULL) {
		data->event_cb(dev, IEEE802154_EVENT_TX_STARTED, (void *)frag);
	}

	reason = RF_runScheduleCmd(data->rf_handle, first_op, &params, cmd_ieee_tx_callback,
				   RF_EventLastFGCmdDone | RF_EventLastCmdDone);
	if ((reason & (RF_EventLastFGCmdDone | RF_EventLastCmdDone)) == 0) {
		LOG_DBG("TX chain did not complete: 0x%" PRIx64, reason);
		ret = -EIO;
		goto out;
	}

	if (csma && data->cmd_ieee_csma.status != IEEE_DONE_OK) {
		LOG_DBG("Channel access failure (0x%x)", data->cmd_ieee_csma.status);
		ret = data->cmd_ieee_csma.status == IEEE_DONE_BUSY ? -EBUSY : -EIO;
		goto out;
	}

	if (data->cmd_ieee_tx.status != IEEE_DONE_OK) {
		LOG_DBG("Transmit failed (0x%x)", data->cmd_ieee_tx.status);
		ret = -EIO;
		goto out;
	}

	if (!ack) {
		ret = 0;
		goto out;
	}

	if (k_sem_take(&data->ack_sem, K_USEC(CC13X4_SUBGHZ_ACK_WAIT_US)) != 0) {
		LOG_DBG("No acknowledgment for sequence %u", seq);
		ret = -ENOMSG;
		goto out;
	}

	build_and_handle_ack(data, seq);
	ret = 0;

out:
	data->ack_waiting = false;
	k_mutex_unlock(&data->lock);
	return ret;
}

static uint8_t ieee802154_cc13x4_cc26x4_subghz_get_acc(const struct device *dev)
{
	ARG_UNUSED(dev);

	return CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_DELAY_TRX_ACC;
}

static int ieee802154_cc13x4_cc26x4_subghz_start(const struct device *dev)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	int ret = 0;

	k_mutex_lock(&data->lock, K_FOREVER);

	if (!data->is_up) {
		data->rx_cmd_handle = RF_ALLOC_ERROR;
		/* Mark the interface active before scheduling RX so an immediate scheduler
		 * preemption can safely re-submit the background RX.
		 */
		data->is_up = true;
		ret = start_rx(data);
		if (ret) {
			data->is_up = false;
		}
	}

	k_mutex_unlock(&data->lock);
	return ret;
}

static int ieee802154_cc13x4_cc26x4_subghz_stop(const struct device *dev)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	int ret;

	k_mutex_lock(&data->lock, K_FOREVER);

	data->is_up = false;
	data->rx_cmd_handle = RF_ALLOC_ERROR;

	ret = flush_radio(data);
	if (!ret) {
		/* power down the radio */
		RF_yield(data->rf_handle);
	}

	k_mutex_unlock(&data->lock);
	return ret;
}

static void ed_scan_callback(RF_Handle handle, RF_CmdHandle ch, RF_EventMask events)
{
	const struct device *dev = DEVICE_DT_INST_GET(0);
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	energy_scan_done_cb_t cb = data->ed_scan_done_cb;

	ARG_UNUSED(handle);
	ARG_UNUSED(ch);

	if (events & (RF_EventLastCmdDone | RF_EventCmdCancelled | RF_EventCmdAborted |
		      RF_EventCmdStopped)) {
		data->ed_scan_busy = false;

		if (data->cmd_ieee_ed_scan.status != IEEE_DONE_OK) {
			LOG_WRN("ED scan ended: events=0x%" PRIx64 " status=0x%x setup=0x%x",
				events, data->cmd_ieee_ed_scan.status,
				data->cmd_radio_setup_pa.status);
		}

		/* ED_SCAN replaced the background RX command, bring RX back */
		if (data->is_up && schedule_rx(data) != 0) {
			LOG_ERR("Failed to restart RX after ED scan");
		}

		if ((events & RF_EventLastCmdDone) && cb != NULL) {
			cb(dev, data->cmd_ieee_ed_scan.maxRssi);
		}
	}
}

static int ieee802154_cc13x4_cc26x4_subghz_ed_scan(const struct device *dev, uint16_t duration,
						   energy_scan_done_cb_t done_cb)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	RF_ScheduleCmdParams params;
	RF_CmdHandle handle;
	int ret = 0;

	if (done_cb == NULL || duration == 0U) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);

	if (data->ed_scan_busy) {
		ret = -EBUSY;
		goto out;
	}

	if (!data->is_up) {
		ret = -EIO;
		goto out;
	}

	/*
	 * CMD_IEEE_ED_SCAN is a background command like CMD_IEEE_RX and only one of them can
	 * run, so a never-ending RX would block the scan forever. Stop RX; the scan callback
	 * starts it again.
	 */
	data->rx_cmd_handle = RF_ALLOC_ERROR;
	ret = flush_radio(data);
	if (ret) {
		goto out;
	}

	/* the synthesizer is tuned by CMD_FS, the scan channel field stays 0 */
	ret = tune_frequency(data);
	if (ret) {
		goto out;
	}

	data->cmd_ieee_ed_scan = RF_cmdIeeeEdScan_cc13x4_subghz_ieee;
	data->cmd_ieee_ed_scan.channel = 0;
	data->cmd_ieee_ed_scan.ccaRssiThr = data->cmd_ieee_rx.ccaRssiThr;
	data->cmd_ieee_ed_scan.status = IDLE;
	data->cmd_ieee_ed_scan.endTrigger.triggerType = TRIG_REL_START;
	data->cmd_ieee_ed_scan.endTrigger.pastTrig = 1;
	/* duration is in ms */
	data->cmd_ieee_ed_scan.endTime = RF_convertUsToRatTicks((uint32_t)duration * 1000U);

	data->ed_scan_done_cb = done_cb;
	data->ed_scan_busy = true;

	RF_ScheduleCmdParams_init(&params);
	params.allowDelay = RF_AllowDelayAny;

	handle = RF_scheduleCmd(data->rf_handle, (RF_Op *)&data->cmd_ieee_ed_scan, &params,
				ed_scan_callback, RF_EventLastCmdDone);
	if (handle < 0) {
		LOG_ERR("RF_scheduleCmd(ED_SCAN) failed: %d", handle);
		data->ed_scan_busy = false;
		schedule_rx(data);
		ret = -EIO;
	}

out:
	k_mutex_unlock(&data->lock);
	return ret;
}

/* Index of a source match entry, or CC13X4_SUBGHZ_SRC_MATCH_NONE */
static uint8_t find_short_entry(struct ieee802154_cc13x4_cc26x4_subghz_data *data, uint16_t addr)
{
	for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_SHORT_NUM; i++) {
		if ((data->src_match_short.srcMatchEn[i / 32] & BIT(i % 32)) &&
		    data->src_match_short.shortAddrEnt[i].shortAddr == addr) {
			return i;
		}
	}
	return CC13X4_SUBGHZ_SRC_MATCH_NONE;
}

static uint8_t find_free_short_entry(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_SHORT_NUM; i++) {
		if (!(data->src_match_short.srcMatchEn[i / 32] & BIT(i % 32))) {
			return i;
		}
	}
	return CC13X4_SUBGHZ_SRC_MATCH_NONE;
}

static uint8_t find_ext_entry(struct ieee802154_cc13x4_cc26x4_subghz_data *data, uint64_t addr)
{
	for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_EXT_NUM; i++) {
		if ((data->src_match_ext.srcMatchEn[i / 32] & BIT(i % 32)) &&
		    data->src_match_ext.extAddrEnt[i] == addr) {
			return i;
		}
	}
	return CC13X4_SUBGHZ_SRC_MATCH_NONE;
}

static uint8_t find_free_ext_entry(struct ieee802154_cc13x4_cc26x4_subghz_data *data)
{
	for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_EXT_NUM; i++) {
		if (!(data->src_match_ext.srcMatchEn[i / 32] & BIT(i % 32))) {
			return i;
		}
	}
	return CC13X4_SUBGHZ_SRC_MATCH_NONE;
}

/*
 * Enable or disable a source match entry. A running RX command owns the tables, so it
 * has to be changed through CMD_IEEE_MOD_SRC_MATCH; otherwise the tables are updated directly.
 */
static void modify_src_match(struct ieee802154_cc13x4_cc26x4_subghz_data *data, uint8_t idx,
			     bool extended, bool enable)
{
	volatile uint32_t *match_en =
		extended ? data->src_match_ext.srcMatchEn : data->src_match_short.srcMatchEn;
	volatile uint32_t *pend_en =
		extended ? data->src_match_ext.srcPendEn : data->src_match_short.srcPendEn;

	if (rx_running(data)) {
		memset((void *)&data->cmd_ieee_mod_src_match, 0,
		       sizeof(data->cmd_ieee_mod_src_match));
		data->cmd_ieee_mod_src_match.commandNo = CMD_IEEE_MOD_SRC_MATCH;
		data->cmd_ieee_mod_src_match.options.bEnable = enable ? 1 : 0;
		/* the pending bit and the enable bit are the same thing for us */
		data->cmd_ieee_mod_src_match.options.srcPend = enable ? 1 : 0;
		data->cmd_ieee_mod_src_match.options.entryType = extended ? 1 : 0;
		data->cmd_ieee_mod_src_match.entryNo = idx;

		RF_Stat st;

		st = RF_runImmediateCmd(data->rf_handle, (uint32_t *)&data->cmd_ieee_mod_src_match);
		if (st == RF_StatCmdDoneSuccess) {
			return;
		}
		LOG_WRN("CMD_IEEE_MOD_SRC_MATCH failed, updating the table directly");
	}

	if (enable) {
		pend_en[idx / 32] |= BIT(idx % 32);
		match_en[idx / 32] |= BIT(idx % 32);
	} else {
		pend_en[idx / 32] &= ~BIT(idx % 32);
		match_en[idx / 32] &= ~BIT(idx % 32);
	}
}

static int configure_ack_fpb(struct ieee802154_cc13x4_cc26x4_subghz_data *data,
			     const struct ieee802154_config *config)
{
	uint8_t idx;

	if (config->ack_fpb.addr == NULL) {
		/* no address: enable/disable the whole table (used to clear it) */
		if (!config->ack_fpb.enabled) {
			for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_SHORT_NUM; i++) {
				if (data->src_match_short.srcMatchEn[i / 32] & BIT(i % 32)) {
					modify_src_match(data, i, false, false);
				}
			}
			for (uint8_t i = 0; i < CC13X4_SUBGHZ_SRC_MATCH_EXT_NUM; i++) {
				if (data->src_match_ext.srcMatchEn[i / 32] & BIT(i % 32)) {
					modify_src_match(data, i, true, false);
				}
			}
			return 0;
		}
		return -EINVAL;
	}

	if (config->ack_fpb.extended) {
		uint64_t addr;

		memcpy(&addr, config->ack_fpb.addr, sizeof(addr));
		idx = find_ext_entry(data, addr);

		if (!config->ack_fpb.enabled) {
			if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
				return -ENOENT;
			}
			modify_src_match(data, idx, true, false);
			return 0;
		}

		if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
			idx = find_free_ext_entry(data);
			if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
				return -ENOMEM;
			}
			data->src_match_ext.extAddrEnt[idx] = addr;
		}
		modify_src_match(data, idx, true, true);
	} else {
		uint16_t addr = sys_get_le16(config->ack_fpb.addr);

		idx = find_short_entry(data, addr);

		if (!config->ack_fpb.enabled) {
			if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
				return -ENOENT;
			}
			modify_src_match(data, idx, false, false);
			return 0;
		}

		if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
			idx = find_free_short_entry(data);
			if (idx == CC13X4_SUBGHZ_SRC_MATCH_NONE) {
				return -ENOMEM;
			}
			data->src_match_short.shortAddrEnt[idx].shortAddr = addr;
			data->src_match_short.shortAddrEnt[idx].panId =
				data->cmd_ieee_rx.localPanID;
		}
		modify_src_match(data, idx, false, true);
	}

	return 0;
}

static int ieee802154_cc13x4_cc26x4_subghz_configure(const struct device *dev,
						     enum ieee802154_config_type type,
						     const struct ieee802154_config *config)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	int ret = 0;

	if (config == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&data->lock, K_FOREVER);

	switch (type) {
	case IEEE802154_CONFIG_PROMISCUOUS:
		data->promiscuous = config->promiscuous;
		/* No address filter, no automatic ACKs and all frame types while sniffing */
		data->cmd_ieee_rx.frameFiltOpt.frameFiltEn = config->promiscuous ? 0 : 1;
		data->cmd_ieee_rx.frameFiltOpt.autoAckEn = config->promiscuous ? 0 : 1;
		set_frame_types(data, config->promiscuous);
		ret = apply_rx_filter(data);
		break;

	case IEEE802154_CONFIG_AUTO_ACK_FPB:
		data->auto_ack_fpb = config->auto_ack_fpb.enabled;
		data->cmd_ieee_rx.frameFiltOpt.autoPendEn = config->auto_ack_fpb.enabled ? 1 : 0;
		ret = apply_rx_filter(data);
		break;

	case IEEE802154_CONFIG_ACK_FPB:
		ret = configure_ack_fpb(data, config);
		break;

	case IEEE802154_CONFIG_PAN_COORDINATOR:
		data->cmd_ieee_rx.frameFiltOpt.bPanCoord = config->pan_coordinator ? 1 : 0;
		ret = apply_rx_filter(data);
		break;

	case IEEE802154_CONFIG_RX_ON_WHEN_IDLE:
		/* RX is switched off by stop(); nothing else to do */
		data->rx_on_when_idle = config->rx_on_when_idle;
		break;

	case IEEE802154_CONFIG_EVENT_HANDLER:
		data->event_cb = config->event_handler;
		break;

	default:
		ret = -ENOTSUP;
		break;
	}

	k_mutex_unlock(&data->lock);
	return ret;
}

/* driver-allocated attribute memory - constant across all driver instances */
IEEE802154_DEFINE_PHY_SUPPORTED_CHANNELS(drv_attr, CC13X4_SUBGHZ_CHANNEL_MIN,
					 CC13X4_SUBGHZ_CHANNEL_MAX);

static int ieee802154_cc13x4_cc26x4_subghz_attr_get(const struct device *dev,
						    enum ieee802154_attr attr,
						    struct ieee802154_attr_value *value)
{
	ARG_UNUSED(dev);

	return ieee802154_attr_get_channel_page_and_range(
		attr, IEEE802154_ATTR_PHY_CHANNEL_PAGE_TWO_OQPSK_868_915,
		&drv_attr.phy_supported_channels, value);
}

/* ------------------------------------------------------------------------- */
/* Init                                                                      */
/* ------------------------------------------------------------------------- */

static void ieee802154_cc13x4_cc26x4_subghz_data_init(const struct device *dev)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	uint8_t *mac;

	if (sys_read32(CCFG_BASE + CCFG_O_IEEE_MAC_0) != 0xFFFFFFFF &&
	    sys_read32(CCFG_BASE + CCFG_O_IEEE_MAC_1) != 0xFFFFFFFF) {
		mac = (uint8_t *)(CCFG_BASE + CCFG_O_IEEE_MAC_0);
	} else {
		mac = (uint8_t *)(FCFG1_BASE + FCFG1_O_MAC_15_4_0);
	}

	sys_memcpy_swap(data->mac, mac, sizeof(data->mac));

	/* Circular RX queue of pointer entries (TRM 25.3.2.7) */
	for (int i = 0; i < CC13X4_SUBGHZ_NUM_RX_BUF; i++) {
		memset(&data->rx_entry[i], 0, sizeof(data->rx_entry[i]));
		memset(data->rx_data[i], 0, sizeof(data->rx_data[i]));
		data->rx_entry[i].config.type = DATA_ENTRY_TYPE_PTR;
		data->rx_entry[i].config.lenSz = 1;
		data->rx_entry[i].length = sizeof(data->rx_data[i]);
		data->rx_entry[i].pData = data->rx_data[i];
		data->rx_entry[i].status = DATA_ENTRY_PENDING;
		data->rx_entry[i].pNextEntry =
			(uint8_t *)&data->rx_entry[(i + 1) % CC13X4_SUBGHZ_NUM_RX_BUF];
	}

	data->rx_queue.pCurrEntry = (uint8_t *)&data->rx_entry[0];
	data->rx_queue.pLastEntry = NULL;
	data->rx_read_idx = 0;

	memset((void *)&data->src_match_ext, 0, sizeof(data->src_match_ext));
	memset((void *)&data->src_match_short, 0, sizeof(data->src_match_short));

	data->cmd_fs = RF_cmdFs_cc13x4_subghz_ieee;
	data->cmd_ieee_rx = RF_cmdIeeeRx_cc13x4_subghz_ieee;
	data->cmd_ieee_tx = RF_cmdIeeeTx_cc13x4_subghz_ieee;
	data->cmd_ieee_csma = RF_cmdIeeeCsma_cc13x4_subghz_ieee;
	data->cmd_ieee_ed_scan = RF_cmdIeeeEdScan_cc13x4_subghz_ieee;
	data->cmd_radio_setup_pa = RF_cmdRadioSetup_cc13x4_subghz_ieee;
	data->cmd_ieee_cca_req.commandNo = CMD_IEEE_CCA_REQ;

	data->cmd_ieee_rx.pRxQ = &data->rx_queue;
	data->cmd_ieee_rx.pOutput = NULL;
	data->cmd_ieee_rx.numShortEntries = CC13X4_SUBGHZ_SRC_MATCH_SHORT_NUM;
	data->cmd_ieee_rx.pShortEntryList = (void *)&data->src_match_short;
	data->cmd_ieee_rx.numExtEntries = CC13X4_SUBGHZ_SRC_MATCH_EXT_NUM;
	data->cmd_ieee_rx.pExtEntryList = (uint32_t *)&data->src_match_ext;
	data->cmd_ieee_rx.ccaRssiThr = CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_CS_THRESHOLD;
	/* the RF core sends the immediate ACKs, the frame pending bit follows AUTO_ACK_FPB */
	data->cmd_ieee_rx.frameFiltOpt.autoAckEn = 1;
	data->cmd_ieee_rx.frameFiltOpt.autoPendEn = 0;
	data->cmd_ieee_rx.frameFiltOpt.bPendDataReqOnly = 1;
	data->cmd_ieee_rx.rxConfig.bAutoFlushIgn = 1;
	set_frame_types(data, false);

	data->channel = CC13X4_SUBGHZ_DEFAULT_CHANNEL;
	data->rx_on_when_idle = true;
	data->rx_cmd_handle = RF_ALLOC_ERROR;
	data->tx_cmd_handle = RF_ALLOC_ERROR;

	k_mutex_init(&data->lock);
	k_mutex_init(&data->rx_lock);
	k_sem_init(&data->ack_sem, 0, 1);
	k_work_init(&data->rx_work, rx_work_handler);
}

static void ieee802154_cc13x4_cc26x4_subghz_iface_init(struct net_if *iface)
{
	const struct device *dev = net_if_get_device(iface);
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;

	net_if_set_link_addr(iface, data->mac, sizeof(data->mac), NET_LINK_IEEE802154);

	data->iface = iface;

	ieee802154_init(iface);
}

static const struct ieee802154_radio_api ieee802154_cc13x4_cc26x4_subghz_radio_api = {
	.iface_api.init = ieee802154_cc13x4_cc26x4_subghz_iface_init,

	.get_capabilities = ieee802154_cc13x4_cc26x4_subghz_get_capabilities,
	.cca = ieee802154_cc13x4_cc26x4_subghz_cca,
	.set_channel = ieee802154_cc13x4_cc26x4_subghz_set_channel,
	.filter = ieee802154_cc13x4_cc26x4_subghz_filter,
	.set_txpower = ieee802154_cc13x4_cc26x4_subghz_set_txpower,
	.tx = ieee802154_cc13x4_cc26x4_subghz_tx,
	.start = ieee802154_cc13x4_cc26x4_subghz_start,
	.stop = ieee802154_cc13x4_cc26x4_subghz_stop,
	.ed_scan = ieee802154_cc13x4_cc26x4_subghz_ed_scan,
	.get_sch_acc = ieee802154_cc13x4_cc26x4_subghz_get_acc,
	.configure = ieee802154_cc13x4_cc26x4_subghz_configure,
	.attr_get = ieee802154_cc13x4_cc26x4_subghz_attr_get,
};

static int ieee802154_cc13x4_cc26x4_subghz_init(const struct device *dev)
{
	struct ieee802154_cc13x4_cc26x4_subghz_data *data = dev->data;
	RF_Params rf_params;
	RF_EventMask reason;

	ieee802154_cc13x4_cc26x4_subghz_data_init(dev);

	RF_Params_init(&rf_params);
	rf_params.pErrCb = client_error_callback;
	rf_params.pClientEventCb = client_event_callback;

	data->rf_handle = RF_open(&data->rf_object, &RF_prop_cc13x4_subghz_ieee,
				  (RF_RadioSetup *)&data->cmd_radio_setup_pa, &rf_params);
	if (data->rf_handle == NULL) {
		LOG_ERR("RF_open() failed");
		return -EIO;
	}

	/*
	 * Run CMD_FS once to ensure RF_currClient is not NULL.
	 * RF_currClient is a static variable in the TI RF driver library.
	 * If this is not done, then even CMD_ABORT fails.
	 * The RF driver repeats this command at every power-up (after RF_yield() or a sleepy
	 * device's radio off period), so use a frequency the synthesizer can lock to. The RX
	 * command programs the real channel afterwards.
	 */
	data->cmd_fs.status = IDLE;
	data->cmd_fs.pNextOp = NULL;
	data->cmd_fs.condition.rule = COND_NEVER;
	data->cmd_fs.startTrigger.triggerType = TRIG_NOW;
	data->cmd_fs.startTrigger.pastTrig = 1;
	data->cmd_fs.synthConf.bTxMode = false;
	data->cmd_fs.frequency = CC13X4_SUBGHZ_CHANNEL_TO_FREQ_MHZ(data->channel);
	data->cmd_fs.fractFreq = 0;

	reason = RF_runCmd(data->rf_handle, (RF_Op *)&data->cmd_fs, RF_PriorityNormal, NULL, 0);
	if (reason != RF_EventLastCmdDone) {
		LOG_ERR("Initial CMD_FS failed: 0x%" PRIx64 " status=0x%x", reason,
			data->cmd_fs.status);
		RF_yield(data->rf_handle);
		return -EIO;
	}

	if (data->cmd_radio_setup_pa.status != DONE_OK) {
		LOG_ERR("RF setup failed, status 0x%x", data->cmd_radio_setup_pa.status);
	} else {
		LOG_DBG("RF setup status 0x%x, FS %u MHz", data->cmd_radio_setup_pa.status,
			(unsigned int)data->cmd_fs.frequency);
	}

	return 0;
}

#if defined(CONFIG_NET_L2_IEEE802154)
#define L2          IEEE802154_L2
#define L2_CTX_TYPE NET_L2_GET_CTX_TYPE(IEEE802154_L2)
#define MTU         IEEE802154_MTU
#elif defined(CONFIG_NET_L2_OPENTHREAD)
#define L2          OPENTHREAD_L2
#define L2_CTX_TYPE NET_L2_GET_CTX_TYPE(OPENTHREAD_L2)
#define MTU         1280
#elif defined(CONFIG_NET_L2_CUSTOM_IEEE802154)
#define L2          CUSTOM_IEEE802154_L2
#define L2_CTX_TYPE NET_L2_GET_CTX_TYPE(CUSTOM_IEEE802154_L2)
#define MTU         CONFIG_NET_L2_CUSTOM_IEEE802154_MTU
#endif

#if defined(CONFIG_NET_L2_PHY_IEEE802154)
NET_DEVICE_DT_INST_DEFINE(0, ieee802154_cc13x4_cc26x4_subghz_init, NULL,
			  &ieee802154_cc13x4_cc26x4_subghz_dev_data, NULL,
			  CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_INIT_PRIO,
			  &ieee802154_cc13x4_cc26x4_subghz_radio_api, L2, L2_CTX_TYPE, MTU);
#else
DEVICE_DT_INST_DEFINE(0, ieee802154_cc13x4_cc26x4_subghz_init, NULL,
		      &ieee802154_cc13x4_cc26x4_subghz_dev_data, NULL, POST_KERNEL,
		      CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ_INIT_PRIO,
		      &ieee802154_cc13x4_cc26x4_subghz_radio_api);
#endif
