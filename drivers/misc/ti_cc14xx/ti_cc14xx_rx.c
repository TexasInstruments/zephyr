/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>

#include "ti_cc14xx.h"

LOG_MODULE_DECLARE(ti_cc14xx, CONFIG_TI_CC14XX_LOG_LEVEL);

struct ti_cc14xx_event {
	uint64_t observed;
	uint64_t subscribed;
	ti_cc14xx_callback_t cb;
	const void *ctx;
};

static void ti_cc14xx_set_target(struct ti_cc14xx_event *ev, ti_cc14xx_callback_t cb,
				 const void *ctx, uint64_t events)
{
	ev->cb = cb;
	ev->ctx = ctx;
	ev->subscribed |= events;
}

static void ti_cc14xx_general_event(const struct device *dev, struct ti_cc14xx_event *ev,
				    uint64_t event)
{
	struct ti_cc14xx_data *data = dev->data;

	ev->observed |= event;
	ti_cc14xx_set_target(ev, data->general_cb, NULL, event);
}

static void ti_cc14xx_open_done(const struct device *dev, int err)
{
	struct ti_cc14xx_data *data = dev->data;

	if (data->open_pending) {
		data->open_pending = false;
		data->open_err = err;
		k_sem_give(&data->open_sem);
	}
}

static void ti_cc14xx_config_list_answer(const struct device *dev,
					 const struct ti_cc14xx_req_last_status *ls)
{
	struct ti_cc14xx_data *data = dev->data;

	if (ls->status != TI_CC14XX_STATUS_SUCCESS) {
		LOG_ERR("%s: config list status %u (%d)", dev->name, ls->status, -EIO);
		ti_cc14xx_open_done(dev, -EIO);
		return;
	}

	/* The descriptors follow in config list responses */
	if (ls->header.len > offsetof(struct ti_cc14xx_req_last_status, params)) {
		data->open_remaining = ls->params[0];
	} else {
		data->open_remaining = 0U;
	}
	if (data->open_remaining == 0U) {
		/* Nothing is stored, so no response has to follow */
		ti_cc14xx_open_done(dev, 0);
	}
}

static uint64_t ti_cc14xx_util_event(uint8_t type)
{
	switch (type) {
	case TI_CC14XX_REQ_UTIL_TIME:
		return TI_CC14XX_EVT_RECEIVED_TRX_TIME;
	case TI_CC14XX_REQ_UTIL_RSSI:
		return TI_CC14XX_EVT_GET_RSSI_COMPLETE;
	case TI_CC14XX_REQ_UTIL_INFO_VERSION:
		return TI_CC14XX_EVT_GET_VERSION_COMPLETE;
	case TI_CC14XX_REQ_UTIL_INFO_MAC_UUID:
		return TI_CC14XX_EVT_GET_MAC_UUID_COMPLETE;
	case TI_CC14XX_REQ_UTIL_INFO_DEVICE:
		return TI_CC14XX_EVT_GET_DEVICE_INFO_COMPLETE;
	case TI_CC14XX_REQ_UTIL_ENTER_SSBL:
		return TI_CC14XX_EVT_ENTER_SSBL_COMPLETE;
	case TI_CC14XX_REQ_UTIL_POWER_MODE:
		return TI_CC14XX_EVT_POWER_MODE_COMPLETE;
	case TI_CC14XX_REQ_NV_ALLOCATE:
		return TI_CC14XX_EVT_NV_ALLOCATE_COMPLETE;
	case TI_CC14XX_REQ_NV_INVALIDATE:
		return TI_CC14XX_EVT_NV_INVALIDATE_COMPLETE;
	case TI_CC14XX_REQ_NV_INFO:
		return TI_CC14XX_EVT_NV_INFO_COMPLETE;
	case TI_CC14XX_REQ_NV_ERASE:
		return TI_CC14XX_EVT_NV_ERASE_COMPLETE;
	case TI_CC14XX_REQ_PING:
		return TI_CC14XX_EVT_PING_COMPLETE;
	case TI_CC14XX_REQ_UTIL_RF_MODE:
		return TI_CC14XX_EVT_SET_RF_MODE_COMPLETE;
	case TI_CC14XX_REQ_DIO_SETUP:
		return TI_CC14XX_EVT_DIO_SETUP_COMPLETE;
	case TI_CC14XX_REQ_DEVICE_CONFIG_STORE:
		return TI_CC14XX_EVT_DEVICE_CONFIG_STORE_COMPLETE;
	case TI_CC14XX_REQ_DEVICE_CONFIG_PERSIST:
		return TI_CC14XX_EVT_DEVICE_CONFIG_PERSIST_COMPLETE;
	default:
		return 0U;
	}
}

static void ti_cc14xx_answer(const struct device *dev, const struct ti_cc14xx_req_last_status *ls,
			     const struct ti_cc14xx_status_map *map, struct ti_cc14xx_event *ev)
{
	struct ti_cc14xx_data *data = dev->data;
	bool success = (ls->status == TI_CC14XX_STATUS_SUCCESS);
	struct ti_cc14xx_cfg_entry *cfg;
	k_spinlock_key_t key;
	uint64_t event;

	/* API calls change the registry from other threads */
	key = k_spin_lock(&data->lock);

	switch (map->req) {
	case TI_CC14XX_REQ_CMD_STORE:
		/* Report the store this answers, even if the slot was stored again since */
		ev->observed |= TI_CC14XX_EVT_CMD_STORE_COMPLETE;
		ti_cc14xx_set_target(ev, map->cb, map->ctx, map->events);
		break;
	case TI_CC14XX_REQ_CMD_SUBMIT:
	case TI_CC14XX_REQ_CMD_STOP:
		event = (map->req == TI_CC14XX_REQ_CMD_SUBMIT) ? TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE
							       : TI_CC14XX_EVT_STOP_STATUS;
		ev->observed |= event;
		/* A stop is always reported to the command callback */
		ti_cc14xx_set_target(ev, map->cb, map->ctx,
				     map->events |
					     ((map->req == TI_CC14XX_REQ_CMD_STOP) ? event : 0U));
		break;
	case TI_CC14XX_REQ_STREAM_STORE:
		if (map->md == 0U) {
			ev->observed |= TI_CC14XX_EVT_STREAM_STORE_COMPLETE;
		}
		ti_cc14xx_set_target(ev, map->cb, map->ctx, map->events);
		break;
	case TI_CC14XX_REQ_CONFIG_STORE:
	case TI_CC14XX_REQ_CONFIG_PERSIST:
		if (map->req == TI_CC14XX_REQ_CONFIG_PERSIST) {
			ev->observed |= TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE;
		} else if (map->md == 0U) {
			ev->observed |= TI_CC14XX_EVT_CONFIG_STORE_COMPLETE;
		}
		ti_cc14xx_set_target(ev, map->cb, map->ctx, map->events);
		/* Only the store this answers: the ID may hold a newer one by now */
		cfg = ti_cc14xx_resolve_config(dev, map->id);
		if ((cfg == NULL) || (cfg->gen != map->gen)) {
			break;
		}
		if (!success && (map->req == TI_CC14XX_REQ_CONFIG_STORE)) {
			/* The TRX did not take it, so the next store must send it again */
			cfg->id = TI_CC14XX_RESERVED_ID;
		} else if (success && (map->req == TI_CC14XX_REQ_CONFIG_PERSIST)) {
			/* The TRX keeps this configuration across a shutdown */
			cfg->persisted = true;
		}
		break;
	case TI_CC14XX_REQ_CONFIG_LIST:
		ti_cc14xx_config_list_answer(dev, ls);
		break;
	default:
		event = ti_cc14xx_util_event(map->req);
		ev->observed |= event;
		ti_cc14xx_set_target(ev, map->cb, NULL, event);

		if (map->req == TI_CC14XX_REQ_UTIL_TIME) {
			data->time_sync_pending = false;
		}
		if ((map->req == TI_CC14XX_REQ_UTIL_POWER_MODE) && success &&
		    (map->md == TI_CC14XX_POWER_MODE_SHUTDOWN)) {
			ti_cc14xx_power_down_locked(dev);
		} else if ((map->req == TI_CC14XX_REQ_NV_ERASE) && success) {
			ARRAY_FOR_EACH(data->configs, i) {
				if (data->configs[i].persisted) {
					data->configs[i].id = TI_CC14XX_RESERVED_ID;
				}
			}
		}
		break;
	}

	k_spin_unlock(&data->lock, key);
}

static bool ti_cc14xx_last_status(const struct device *dev, const struct ti_cc14xx_req *req,
				  struct ti_cc14xx_event *ev)
{
	const struct ti_cc14xx_req_last_status *ls = (const struct ti_cc14xx_req_last_status *)req;
	struct ti_cc14xx_status_map *map = ti_cc14xx_peek_status_map(dev);
	/* The host sends no strobes, so a strobe answer matches no request */
	uint8_t type = ls->strobe ? TI_CC14XX_REQ_UTIL_STROBE : ls->req;

	if ((map == NULL) || (map->req != type) || (map->tid != ls->tid)) {
		/* The answers are out of step with the requests: the link needs a reset */
		LOG_ERR("%s: unexpected last status for request %u, transaction %u (%d)", dev->name,
			type, ls->tid, -EIO);
		return false;
	}

	if (ls->status != TI_CC14XX_STATUS_SUCCESS) {
		ev->observed |= TI_CC14XX_EVT_LAST_STATUS_ERROR;
	}

	map = ti_cc14xx_pop_status_map(dev);
	ti_cc14xx_answer(dev, ls, map, ev);
	ti_cc14xx_free_status_map(dev, map);

	return true;
}

static void ti_cc14xx_cmd_status(const struct device *dev, const struct ti_cc14xx_req *req,
				 struct ti_cc14xx_event *ev)
{
	const struct ti_cc14xx_req_cmd_status *cs = (const struct ti_cc14xx_req_cmd_status *)req;
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_cmd *cmd;
	k_spinlock_key_t key;

	ev->observed |= TI_CC14XX_EVT_CMD_STATUS;
	if (cs->chain_action == TI_CC14XX_CHAIN_NONE) {
		ev->observed |= TI_CC14XX_EVT_FINAL_CMD_STATUS;
	}

	key = k_spin_lock(&data->lock);
	cmd = ti_cc14xx_resolve_cmd(dev, cs->slot);
	if (cmd != NULL) {
		ti_cc14xx_set_target(ev, cmd->cb, cmd->store, cmd->events);
	}
	k_spin_unlock(&data->lock, key);
}

static void ti_cc14xx_stream_store(const struct device *dev, const struct ti_cc14xx_req *req,
				   struct ti_cc14xx_event *ev)
{
	const struct ti_cc14xx_req_stream_store *ss =
		(const struct ti_cc14xx_req_stream_store *)req;
	uint16_t len = req->header.len - sizeof(*ss);
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_stream *s;
	k_spinlock_key_t key;

	ev->observed |= TI_CC14XX_EVT_STREAM_STORE_RECEIVED;
	if (ss->md == 0U) {
		ev->observed |= TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED;
	}

	key = k_spin_lock(&data->lock);
	s = ti_cc14xx_resolve_stream(dev, ss->stream_id);
	if (s != NULL) {
		ti_cc14xx_set_target(ev, s->cb, s->rx_buf, s->events);

		if (ss->start != 0U) {
			s->index = 0U;
		}
		if ((s->rx_buf != NULL) && ((s->index + len) <= s->len)) {
			memcpy(&s->rx_buf[s->index], ss->data, len);
			s->index += len;
		} else {
			ev->observed |= TI_CC14XX_EVT_STREAM_STORE_OVERFLOW;
		}
	}
	k_spin_unlock(&data->lock, key);
}

static void ti_cc14xx_stream_flush(const struct device *dev, const struct ti_cc14xx_req *req,
				   struct ti_cc14xx_event *ev)
{
	const struct ti_cc14xx_req_stream_flush *sf =
		(const struct ti_cc14xx_req_stream_flush *)req;
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_stream *s;
	bool send = false;
	k_spinlock_key_t key;

	key = k_spin_lock(&data->lock);
	s = ti_cc14xx_resolve_stream(dev, sf->stream_id);
	if (s == NULL) {
		k_spin_unlock(&data->lock, key);
		return;
	}
	ti_cc14xx_set_target(ev, s->cb, (s->rx_buf != NULL) ? s->rx_buf : s->data, s->events);

	switch (s->type) {
	case TI_CC14XX_STREAM_RX:
		/* Received data failed its CRC on the TRX */
		ev->observed |= TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED;
		if ((s->events & TI_CC14XX_EVT_STREAM_STORE_RECEIVED) != 0U) {
			/* Partial data was reported, so report that it is void */
			ev->subscribed |= TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED;
		}
		break;
	case TI_CC14XX_STREAM_TX:
	case TI_CC14XX_STREAM_TX_START:
		/* The TRX has room for the rest of the stream */
		if (s->type == TI_CC14XX_STREAM_TX_START) {
			s->type = TI_CC14XX_STREAM_TX_CONT;
			/* The application continues the stream on this event */
			ev->observed |= TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED;
		}
		s->limit = s->len;
		atomic_set_bit(&data->stream_pending, s->id);
		send = true;
		break;
	default:
		ev->observed |= TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED;
		break;
	}
	k_spin_unlock(&data->lock, key);

	if (send) {
		ti_cc14xx_send_streams(dev);
	}
}

static void ti_cc14xx_config_list_rsp(const struct device *dev, const struct ti_cc14xx_req *req)
{
	const struct ti_cc14xx_req_config_list_rsp *rsp =
		(const struct ti_cc14xx_req_config_list_rsp *)req;
	struct ti_cc14xx_data *data = dev->data;
	size_t max = (req->header.len - offsetof(struct ti_cc14xx_req_config_list_rsp, streams)) /
		     sizeof(struct ti_cc14xx_stream_descriptor);
	uint8_t count = MIN(rsp->count, max);
	k_spinlock_key_t key;

	key = k_spin_lock(&data->lock);
	for (uint8_t i = 0U; i < count; i++) {
		const struct ti_cc14xx_stream_descriptor *d = &rsp->streams[i];

		if (d->stream_id < TI_CC14XX_MAX_CONFIGS) {
			ti_cc14xx_register_config_locked(dev, d->stream_id, NULL, d->length,
							 d->reference, d->persisted, NULL, 0U);
		}
	}
	k_spin_unlock(&data->lock, key);

	data->open_remaining = (count < data->open_remaining) ? (data->open_remaining - count) : 0U;
	if (data->open_remaining == 0U) {
		ti_cc14xx_open_done(dev, 0);
	}
}

/* Smallest valid record of each request the TRX sends on its own, or 0 if not one */
static size_t ti_cc14xx_trx_req_min_len(uint8_t type)
{
	switch (type) {
	case TI_CC14XX_REQ_INVALID:
	case TI_CC14XX_REQ_TRANSPORT_ERROR:
	case TI_CC14XX_REQ_NV_CORRUPT:
		return sizeof(struct ti_cc14xx_req_header);
	case TI_CC14XX_REQ_LAST_STATUS:
		return sizeof(struct ti_cc14xx_req_last_status);
	case TI_CC14XX_REQ_CMD_STATUS:
		return sizeof(struct ti_cc14xx_req_cmd_status);
	case TI_CC14XX_REQ_STREAM_STORE:
		return sizeof(struct ti_cc14xx_req_stream_store);
	case TI_CC14XX_REQ_STREAM_FLUSH:
		return sizeof(struct ti_cc14xx_req_stream_flush);
	case TI_CC14XX_REQ_CONFIG_LIST_RSP:
		return offsetof(struct ti_cc14xx_req_config_list_rsp, streams);
	case TI_CC14XX_REQ_PING:
		return sizeof(struct ti_cc14xx_req_ping);
	default:
		return 0U;
	}
}

/* Returns false when the records are out of step with the requests */
static bool ti_cc14xx_dispatch(const struct device *dev, const struct ti_cc14xx_req *req)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_event ev = {0};
	size_t min_len = ti_cc14xx_trx_req_min_len(req->header.request);

	/*
	 * Answers to host requests come as last status records. Other opcodes
	 * would consume the status map of another request, so they are dropped.
	 */
	if (min_len == 0U) {
		LOG_WRN("%s: ignoring request %u from the TRX", dev->name, req->header.request);
		return true;
	}
	if (req->header.len < min_len) {
		LOG_ERR("%s: short record %u, len %u (%d)", dev->name, req->header.request,
			req->header.len, -EIO);
		return false;
	}

	switch (req->header.request) {
	case TI_CC14XX_REQ_LAST_STATUS:
		if (!ti_cc14xx_last_status(dev, req, &ev)) {
			return false;
		}
		break;
	case TI_CC14XX_REQ_CMD_STATUS:
		ti_cc14xx_cmd_status(dev, req, &ev);
		break;
	case TI_CC14XX_REQ_STREAM_STORE:
		ti_cc14xx_stream_store(dev, req, &ev);
		break;
	case TI_CC14XX_REQ_STREAM_FLUSH:
		ti_cc14xx_stream_flush(dev, req, &ev);
		break;
	case TI_CC14XX_REQ_CONFIG_LIST_RSP:
		ti_cc14xx_config_list_rsp(dev, req);
		break;
	case TI_CC14XX_REQ_NV_CORRUPT:
		ti_cc14xx_general_event(dev, &ev, TI_CC14XX_EVT_NV_CORRUPT);
		break;
	case TI_CC14XX_REQ_PING:
		/* Ping 0xAE is also echoed as a ping record, which answers no request */
		LOG_DBG("%s: ping reply 0x%02x", dev->name,
			((const struct ti_cc14xx_req_ping *)req)->ping_data);
		break;
	default:
		/* The TRX reports a block it could not take */
		LOG_ERR("%s: transport error record %u (%d)", dev->name, req->header.request, -EIO);
		return false;
	}

	if ((ev.cb != NULL) && ((ev.subscribed & ev.observed) != 0U)) {
		ev.cb(dev, ev.ctx, req, ev.observed, data->user_data);
	}

	return true;
}

/*
 * A block was lost in either direction, so the TRX answers can no longer be
 * matched to the requests. Fail every pending request to its callback, sent
 * or still queued, so no caller waits for an answer that cannot come. The
 * link stays down: nothing more is queued or sent until the application
 * closes and opens the device, which it does on the transport error reported
 * here. Runs on the SPI worker only.
 */
void ti_cc14xx_link_lost(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_status_map *map;
	k_spinlock_key_t key;
	bool first;

	/* The requests not sent yet fail too, after the ones that were sent */
	key = k_spin_lock(&data->lock);
	first = !data->loss_reported;
	data->loss_reported = true;
	data->link_down = true;
	ti_cc14xx_drop_pending_locked(dev);
	k_spin_unlock(&data->lock, key);

	while ((map = ti_cc14xx_pop_status_map(dev)) != NULL) {
		ti_cc14xx_callback_t cb = map->cb;
		const void *ctx = map->ctx;

		ti_cc14xx_free_status_map(dev, map);
		if (cb != NULL) {
			cb(dev, ctx, NULL, TI_CC14XX_EVT_LAST_STATUS_ERROR, data->user_data);
		}
	}
	if (first && (data->general_cb != NULL)) {
		data->general_cb(dev, NULL, NULL, TI_CC14XX_EVT_TRANSPORT_ERROR, data->user_data);
	}
}

/*
 * Ends the session for the cases the transfers do not see: a request that was
 * queued after the link went down, a wake that timed out with its block on
 * the way to the bus, and a time synchronization whose answer did not come,
 * which would otherwise keep the next one out for good.
 */
void ti_cc14xx_lost_work(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct ti_cc14xx_data *data = CONTAINER_OF(dwork, struct ti_cc14xx_data, lost_work);
	k_spinlock_key_t key;
	bool late;
	bool down;

	key = k_spin_lock(&data->lock);
	down = data->link_down;
	late = data->time_sync_pending && sys_timepoint_expired(data->time_sync_end);
	k_spin_unlock(&data->lock, key);

	if (!ti_cc14xx_host_active(data) || (!down && !late)) {
		return;
	}
	if (!down) {
		LOG_ERR("%s: time sync not answered (%d)", data->dev->name, -ETIMEDOUT);
	}
	ti_cc14xx_link_lost(data->dev);
}

static bool ti_cc14xx_rx_crc_ok(const struct device *dev, struct ti_cc14xx_container *rx)
{
	uint8_t len = rx->blk.header.trx.len;
	uint16_t crc;

	crc = crc16_itu_t(TI_CC14XX_CRC_SEED, rx->blk.raw, TI_CC14XX_HDR_LEN + len);
	if (crc != sys_get_be16(&rx->blk.raw[TI_CC14XX_HDR_LEN + len])) {
		LOG_ERR("%s: dropping block with a bad CRC (%d)", dev->name, -EIO);
		return false;
	}

	return true;
}

void ti_cc14xx_rx_process(const struct device *dev, struct ti_cc14xx_container *tx,
			  struct ti_cc14xx_container *rx, bool ok)
{
	struct ti_cc14xx_data *data = dev->data;
	const uint8_t *payload;
	k_spinlock_key_t key;
	uint8_t len;

	if (tx != NULL) {
		ti_cc14xx_free_container(dev, tx);
	}
	if (!ti_cc14xx_host_active(data)) {
		return;
	}

	if ((rx == NULL) || !ok) {
		/* The TRX may or may not have taken the block that was sent */
		ti_cc14xx_link_lost(dev);
		return;
	}
	if (rx->blk.header.trx.len > TI_CC14XX_MAX_TLEN) {
		/* Neither the CRC nor the records of such a block are inside it */
		LOG_ERR("%s: dropping block with length %u (%d)", dev->name, rx->blk.header.trx.len,
			-EIO);
		ti_cc14xx_link_lost(dev);
		return;
	}
	if (IS_ENABLED(CONFIG_TI_CC14XX_VERIFY_RX_CRC) && !ti_cc14xx_rx_crc_ok(dev, rx)) {
		ti_cc14xx_link_lost(dev);
		return;
	}

	key = k_spin_lock(&data->lock);
	data->free_trx_blocks = rx->blk.header.trx.free;
	if (rx->blk.header.trx.tid_tx != 0U) {
		data->tid_ack = rx->blk.header.trx.tid_tx;
	}
	k_spin_unlock(&data->lock, key);

	len = rx->blk.header.trx.len;
	payload = &rx->blk.raw[TI_CC14XX_HDR_LEN];
	LOG_DBG("%s: received %u bytes", dev->name, len);

	for (uint8_t i = 0U; i < len;) {
		const struct ti_cc14xx_req *req = (const struct ti_cc14xx_req *)&payload[i];
		uint8_t left = len - i;

		/* A record shorter than its header, or past the payload, ends the parse */
		if ((left < sizeof(struct ti_cc14xx_req_header)) ||
		    (req->header.len < sizeof(struct ti_cc14xx_req_header)) ||
		    (req->header.len > left)) {
			LOG_ERR("%s: bad record at %u of %u (%d)", dev->name, i, len, -EIO);
			ti_cc14xx_link_lost(dev);
			break;
		}

		if (!ti_cc14xx_dispatch(dev, req)) {
			ti_cc14xx_link_lost(dev);
			break;
		}
		i += req->header.len + TI_CC14XX_PADDING(req->header.len);
	}
}
