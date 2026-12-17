/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc14xx_trx

#include <stddef.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>

#include "ti_cc14xx.h"

LOG_MODULE_REGISTER(ti_cc14xx, CONFIG_TI_CC14XX_LOG_LEVEL);

/*
 * The records go on the wire as they are laid out in memory, and the TRX
 * firmware is little-endian: the multi-byte fields and the bit-fields of the
 * protocol header match it only on a little-endian host.
 */
BUILD_ASSERT(IS_ENABLED(CONFIG_LITTLE_ENDIAN), "The CC14xx protocol needs a little-endian host");

/* The TRX firmware uses one-byte fields: check the wire layout */
BUILD_ASSERT(sizeof(union ti_cc14xx_transaction_header) == 4U);
BUILD_ASSERT(sizeof(struct ti_cc14xx_req_header) == 2U);
BUILD_ASSERT(sizeof(struct ti_cc14xx_req_util_power_mode) == 3U);
BUILD_ASSERT(offsetof(struct ti_cc14xx_req_util_power_mode, mode) == 2U);
BUILD_ASSERT(sizeof(struct ti_cc14xx_req_util_rf_mode) == 3U);
BUILD_ASSERT(sizeof(struct ti_cc14xx_req_transport_error) == 4U);
BUILD_ASSERT(sizeof(struct ti_cc14xx_device_config) == 16U);

static bool ti_cc14xx_on_worker(struct ti_cc14xx_data *data)
{
	return k_current_get() == k_work_queue_thread_get(&data->workq);
}

/*
 * API calls run one at a time. A callback runs on the SPI worker, which must
 * not wait for a thread in an API call, so it only gets in when no call runs.
 */
static int ti_cc14xx_enter(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	bool no_wait = k_is_in_isr() || ti_cc14xx_on_worker(data);

	if (k_sem_take(&data->api_sem, no_wait ? K_NO_WAIT : K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS)) !=
	    0) {
		LOG_ERR("%s: device busy (%d)", dev->name, -EBUSY);
		return -EBUSY;
	}
	if (atomic_get(&data->state) != TI_CC14XX_STATE_OPEN) {
		k_sem_give(&data->api_sem);
		LOG_ERR("%s: not open (%d)", dev->name, -ENODEV);
		return -ENODEV;
	}
	if (data->link_down) {
		k_sem_give(&data->api_sem);
		LOG_ERR("%s: link lost, close and open the device (%d)", dev->name, -ENETDOWN);
		return -ENETDOWN;
	}

	return 0;
}

static void ti_cc14xx_exit(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;

	k_sem_give(&data->api_sem);
}

struct ti_cc14xx_container *ti_cc14xx_pool_alloc(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_container *c;

	if (k_mem_slab_alloc(&data->slab, (void **)&c, K_NO_WAIT) != 0) {
		return NULL;
	}
	memset(c, 0, sizeof(*c));
	sys_slist_init(&c->maps);
	c->in_use = true;

	return c;
}

bool ti_cc14xx_pool_free_locked(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;
	uintptr_t offset = (uintptr_t)c - (uintptr_t)data->pool;

	/* Only the start of a block of this pool, and only once */
	if ((offset >= sizeof(data->pool)) || ((offset % sizeof(*c)) != 0U) || !c->in_use) {
		LOG_ERR("%s: bad buffer free %p", dev->name, (void *)c);
		return false;
	}
	c->in_use = false;
	k_mem_slab_free(&data->slab, c);

	return true;
}

static void ti_cc14xx_free_status_map_locked(struct ti_cc14xx_status_map *map)
{
	map->req = TI_CC14XX_REQ_INVALID;
}

void ti_cc14xx_free_status_map(const struct device *dev, struct ti_cc14xx_status_map *map)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	ti_cc14xx_free_status_map_locked(map);
	k_spin_unlock(&data->lock, key);
}

struct ti_cc14xx_status_map *ti_cc14xx_pop_status_map(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	sys_snode_t *node = sys_slist_get(&data->status_queue);

	k_spin_unlock(&data->lock, key);

	return SYS_SLIST_CONTAINER(node, (struct ti_cc14xx_status_map *)NULL, node);
}

struct ti_cc14xx_status_map *ti_cc14xx_peek_status_map(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	sys_snode_t *node = sys_slist_peek_head(&data->status_queue);

	k_spin_unlock(&data->lock, key);

	return SYS_SLIST_CONTAINER(node, (struct ti_cc14xx_status_map *)NULL, node);
}

static struct ti_cc14xx_status_map *ti_cc14xx_get_status_map(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_status_map *map = NULL;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	for (size_t i = 0; i < ARRAY_SIZE(data->maps); i++) {
		if (data->maps[data->map_index].req == TI_CC14XX_REQ_INVALID) {
			map = &data->maps[data->map_index];
			/* Any valid type marks the map as taken until it is filled in */
			map->req = TI_CC14XX_REQ_CMD_STATUS;
			break;
		}
		data->map_index = (data->map_index + 1U) % ARRAY_SIZE(data->maps);
	}
	k_spin_unlock(&data->lock, key);

	return map;
}

static size_t ti_cc14xx_free_maps(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	size_t n = 0U;

	ARRAY_FOR_EACH(data->maps, i) {
		if (data->maps[i].req == TI_CC14XX_REQ_INVALID) {
			n++;
		}
	}
	k_spin_unlock(&data->lock, key);

	return n;
}

/*
 * Wait until n status maps are free, before a container is taken: requests in
 * a container held by this thread are not sent, so their answers could never
 * free a map. API calls run one at a time and the SPI worker only frees maps,
 * so the maps stay free until the requests take them.
 */
static int ti_cc14xx_wait_maps(const struct device *dev, size_t n)
{
	struct ti_cc14xx_data *data = dev->data;
	k_timepoint_t end = sys_timepoint_calc(K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));

	while (ti_cc14xx_free_maps(dev) < n) {
		if (k_is_in_isr() || ti_cc14xx_on_worker(data) || sys_timepoint_expired(end)) {
			LOG_ERR("%s: too many requests pending (%d)", dev->name, -ENOMEM);
			return -ENOMEM;
		}
		k_sleep(K_TICKS(1));
	}

	return 0;
}

static void ti_cc14xx_free_container_locked(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;
	sys_snode_t *node;

	while ((node = sys_slist_get(&c->maps)) != NULL) {
		ti_cc14xx_free_status_map_locked(
			CONTAINER_OF(node, struct ti_cc14xx_status_map, node));
	}
	if (ti_cc14xx_pool_free_locked(dev, c)) {
		data->free_tx_containers++;
	}
}

void ti_cc14xx_free_container(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	ti_cc14xx_free_container_locked(dev, c);
	k_spin_unlock(&data->lock, key);
}

struct ti_cc14xx_container *ti_cc14xx_next_container_locked(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	sys_snode_t *node = sys_slist_get(&data->tx_queue);
	struct ti_cc14xx_container *c;
	struct ti_cc14xx_status_map *map;

	if (node == NULL) {
		return NULL;
	}
	c = CONTAINER_OF(node, struct ti_cc14xx_container, node);

	/* Note a get-time request before its status map leaves the container */
	c->has_time_req = false;
	SYS_SLIST_FOR_EACH_CONTAINER(&c->maps, map, node) {
		if (map->req == TI_CC14XX_REQ_UTIL_TIME) {
			c->has_time_req = true;
			break;
		}
	}

	return c;
}

/*
 * Requests are packed into the last queued container while they fit, so a
 * burst of small requests goes out in one transaction.
 */
static struct ti_cc14xx_container *ti_cc14xx_get_container(const struct device *dev,
							   uint8_t min_len)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_container *c = NULL;
	bool reused = false;
	sys_snode_t *tail;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	tail = sys_slist_peek_tail(&data->tx_queue);
	if (tail != NULL) {
		struct ti_cc14xx_container *last =
			CONTAINER_OF(tail, struct ti_cc14xx_container, node);

		if ((last->index != TI_CC14XX_MAX_TLEN) &&
		    ((last->index + min_len + TI_CC14XX_PADDING(last->index)) <=
		     TI_CC14XX_MAX_TLEN)) {
			(void)sys_slist_find_and_remove(&data->tx_queue, tail);
			memset(&last->blk.raw[TI_CC14XX_HDR_LEN + last->index], 0,
			       TI_CC14XX_CRC_LEN);
			/* It is sent again with the TID it had */
			data->tid_tx = (data->tid_tx == TI_CC14XX_TID_FIRST) ? TI_CC14XX_TID_LAST
									     : (data->tid_tx - 1U);
			c = last;
			reused = true;
		}
	}

	if ((c == NULL) && (data->free_tx_containers > 0U)) {
		c = ti_cc14xx_pool_alloc(dev);
		if (c != NULL) {
			data->free_tx_containers--;
		}
	}

	if (c != NULL) {
		c->reused = reused;
		c->start_index = c->index;
		c->start_map = sys_slist_peek_tail(&c->maps);
	}
	k_spin_unlock(&data->lock, key);

	return c;
}

static struct ti_cc14xx_container *ti_cc14xx_wait_container(const struct device *dev,
							    uint8_t min_len)
{
	struct ti_cc14xx_data *data = dev->data;
	k_timepoint_t end = sys_timepoint_calc(K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));
	struct ti_cc14xx_container *c = ti_cc14xx_get_container(dev, min_len);

	/* Containers are freed by the SPI worker, so it cannot wait for one */
	while ((c == NULL) && !k_is_in_isr() && !ti_cc14xx_on_worker(data) &&
	       !sys_timepoint_expired(end)) {
		k_sleep(K_TICKS(1));
		c = ti_cc14xx_get_container(dev, min_len);
	}
	if (c == NULL) {
		LOG_ERR("%s: no free SPI buffer (%d)", dev->name, -ENOMEM);
	}

	return c;
}

static void *ti_cc14xx_next_request(struct ti_cc14xx_container *c, uint8_t len)
{
	uint8_t pad = TI_CC14XX_PADDING(c->index);
	void *req;

	if ((c->index + len + pad) > TI_CC14XX_MAX_TLEN) {
		return NULL;
	}
	c->index += pad;
	req = &c->blk.raw[TI_CC14XX_HDR_LEN + c->index];
	c->index += len;

	return req;
}

/* A block that cannot be sent any more: its requests fail with the ones already sent */
static void ti_cc14xx_fail_container_locked(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;

	if (c == data->wake_tx) {
		data->wake_tx = NULL;
		data->wake_ok = false;
		data->wake_wait = false;
	}
	sys_slist_merge_slist(&data->status_queue, &c->maps);
	ti_cc14xx_free_container_locked(dev, c);
}

static void ti_cc14xx_send_container_locked(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;
	uint16_t crc;

	if (data->link_down) {
		/*
		 * The link was lost while the caller held this block. It may carry
		 * requests accepted before, so the worker fails them to their callbacks.
		 */
		ti_cc14xx_fail_container_locked(dev, c);
		data->capture_time_cb = NULL;
		data->time_sync_pending = false;
		(void)k_work_reschedule_for_queue(&data->workq, &data->lost_work, K_NO_WAIT);
		return;
	}

	/* The TRX expects whole words; some SPI controllers also need it */
	if ((c->index + TI_CC14XX_PADDING(c->index)) <= TI_CC14XX_MAX_TLEN) {
		c->index += TI_CC14XX_PADDING(c->index);
	}

	c->blk.header.host.len = c->index;
	c->blk.header.host.tid_tx = data->tid_tx;
	c->blk.header.host.tid_ack = data->tid_ack;
	data->tid_tx =
		(data->tid_tx == TI_CC14XX_TID_LAST) ? TI_CC14XX_TID_FIRST : (data->tid_tx + 1U);

	crc = crc16_itu_t(TI_CC14XX_CRC_SEED, c->blk.raw, TI_CC14XX_HDR_LEN + c->index);
	sys_put_be16(crc, &c->blk.raw[TI_CC14XX_HDR_LEN + c->index]);

	sys_slist_append(&data->tx_queue, &c->node);
	ti_cc14xx_spi_kick_locked(dev);
}

static void ti_cc14xx_send_container(const struct device *dev, struct ti_cc14xx_container *c)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	ti_cc14xx_send_container_locked(dev, c);
	k_spin_unlock(&data->lock, key);
}

/*
 * Give back a container after a request failed to build. A new one is freed;
 * one taken back from the TX queue drops only the failed request and is queued
 * again with the requests it already held.
 */
static void ti_cc14xx_cancel_container(const struct device *dev, struct ti_cc14xx_container *c)
{
	sys_snode_t *tail;

	if (!c->reused) {
		ti_cc14xx_free_container(dev, c);
		return;
	}

	while ((tail = sys_slist_peek_tail(&c->maps)) != c->start_map) {
		(void)sys_slist_find_and_remove(&c->maps, tail);
		ti_cc14xx_free_status_map(dev,
					  CONTAINER_OF(tail, struct ti_cc14xx_status_map, node));
	}
	memset(&c->blk.raw[TI_CC14XX_HDR_LEN + c->start_index], 0, c->index - c->start_index);
	c->index = c->start_index;
	ti_cc14xx_send_container(dev, c);
}

static int ti_cc14xx_add_map(const struct device *dev, struct ti_cc14xx_container *c,
			     const struct ti_cc14xx_status_map *tmpl)
{
	struct ti_cc14xx_status_map *map = ti_cc14xx_get_status_map(dev);

	if (map == NULL) {
		LOG_ERR("%s: too many requests pending (%d)", dev->name, -ENOMEM);
		return -ENOMEM;
	}
	map->md = tmpl->md;
	map->id = tmpl->id;
	map->cb = tmpl->cb;
	map->ctx = tmpl->ctx;
	map->events = tmpl->events;
	map->gen = tmpl->gen;
	map->req = tmpl->req;
	sys_slist_append(&c->maps, &map->node);

	return 0;
}

/* Queue one request record, answered by one last status */
static int ti_cc14xx_queue_req(const struct device *dev, const void *req, uint8_t len,
			       const struct ti_cc14xx_status_map *tmpl)
{
	struct ti_cc14xx_container *c;
	struct ti_cc14xx_req_header *hdr;
	int ret;

	ret = ti_cc14xx_wait_maps(dev, 1U);
	if (ret < 0) {
		return ret;
	}
	c = ti_cc14xx_wait_container(dev, len);
	if (c == NULL) {
		return -ENOMEM;
	}

	hdr = ti_cc14xx_next_request(c, len);
	if (hdr == NULL) {
		ti_cc14xx_cancel_container(dev, c);
		return -ENOMEM;
	}
	memcpy(hdr, req, len);
	hdr->len = len;
	hdr->request = tmpl->req;

	ret = ti_cc14xx_add_map(dev, c, tmpl);
	if (ret < 0) {
		ti_cc14xx_cancel_container(dev, c);
		return ret;
	}

	LOG_DBG("%s: request %u queued", dev->name, tmpl->req);
	ti_cc14xx_send_container(dev, c);

	return 0;
}

static int ti_cc14xx_util_req(const struct device *dev, const void *req, uint8_t len, uint8_t type,
			      uint8_t md, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_status_map tmpl = {
		.req = type,
		.md = md,
		.id = TI_CC14XX_RESERVED_ID,
		.cb = cb,
	};
	int ret;

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}
	ret = ti_cc14xx_queue_req(dev, req, len, &tmpl);
	ti_cc14xx_exit(dev);
	if (ret < 0) {
		LOG_ERR("%s: request %u failed (%d)", dev->name, type, ret);
	}

	return ret;
}

/* The resolve functions are called with the lock held */
struct ti_cc14xx_cmd *ti_cc14xx_resolve_cmd(const struct device *dev, uint8_t slot)
{
	struct ti_cc14xx_data *data = dev->data;

	if ((slot < ARRAY_SIZE(data->cmds)) && (data->cmds[slot].slot != TI_CC14XX_RESERVED_ID)) {
		return &data->cmds[slot];
	}

	return NULL;
}

struct ti_cc14xx_stream *ti_cc14xx_resolve_stream(const struct device *dev, uint8_t id)
{
	struct ti_cc14xx_data *data = dev->data;

	if ((id < ARRAY_SIZE(data->streams)) && (data->streams[id].id != TI_CC14XX_RESERVED_ID)) {
		return &data->streams[id];
	}

	return NULL;
}

struct ti_cc14xx_cfg_entry *ti_cc14xx_resolve_config(const struct device *dev, uint8_t id)
{
	struct ti_cc14xx_data *data = dev->data;

	if ((id < ARRAY_SIZE(data->configs)) && (data->configs[id].id != TI_CC14XX_RESERVED_ID)) {
		return &data->configs[id];
	}

	return NULL;
}

void ti_cc14xx_register_config_locked(const struct device *dev, uint8_t id, const uint8_t *buf,
				      uint16_t len, uint32_t reference, bool persisted,
				      ti_cc14xx_callback_t cb, uint64_t events)
{
	struct ti_cc14xx_data *data = dev->data;

	data->configs[id] = (struct ti_cc14xx_cfg_entry){
		.id = id,
		.persisted = persisted,
		.len = len,
		.data = buf,
		.reference = reference,
		.cb = cb,
		.events = events | TI_CC14XX_EVT_LAST_STATUS_ERROR,
	};
}

static void ti_cc14xx_register_stream(const struct device *dev, uint8_t id, const uint8_t *buf,
				      uint8_t *rx_buf, uint16_t len, uint16_t limit,
				      uint8_t retention, uint8_t type, ti_cc14xx_callback_t cb,
				      uint64_t events)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->streams[id] = (struct ti_cc14xx_stream){
		.id = id,
		.retention = retention,
		.len = len,
		.limit = limit,
		.data = buf,
		.rx_buf = rx_buf,
		.cb = cb,
		.events = events | TI_CC14XX_EVT_LAST_STATUS_ERROR |
			  TI_CC14XX_EVT_STREAM_STORE_OVERFLOW,
		.type = type,
	};
	atomic_clear_bit(&data->stream_pending, id);
	k_spin_unlock(&data->lock, key);
}

static void ti_cc14xx_clear_registry_locked(const struct device *dev, bool keep_persisted)
{
	struct ti_cc14xx_data *data = dev->data;

	ARRAY_FOR_EACH(data->cmds, i) {
		data->cmds[i].slot = TI_CC14XX_RESERVED_ID;
	}
	ARRAY_FOR_EACH(data->configs, i) {
		if (!keep_persisted || !data->configs[i].persisted) {
			data->configs[i].id = TI_CC14XX_RESERVED_ID;
		}
	}
	ARRAY_FOR_EACH(data->streams, i) {
		data->streams[i].id = TI_CC14XX_RESERVED_ID;
	}
	atomic_clear(&data->stream_pending);
}

static void ti_cc14xx_reset_link_locked(struct ti_cc14xx_data *data)
{
	data->tid_tx = TI_CC14XX_TID_FIRST;
	data->tid_ack = TI_CC14XX_TID_FIRST;
	data->free_trx_blocks = TI_CC14XX_MAX_TRX_BLOCKS;
}

void ti_cc14xx_reset_link(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	ti_cc14xx_reset_link_locked(data);
	k_spin_unlock(&data->lock, key);
}

void ti_cc14xx_power_down_locked(const struct device *dev)
{
	ti_cc14xx_reset_link_locked(dev->data);
	/* The TRX loses everything not persisted in NV */
	ti_cc14xx_clear_registry_locked(dev, true);
}

/*
 * The link is lost: the requests that wait to be sent cannot be answered
 * either. Their status maps join the ones of the requests already sent, so
 * the caller fails them all in order, and nothing more goes out for them.
 */
void ti_cc14xx_drop_pending_locked(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	sys_snode_t *node;

	while ((node = sys_slist_get(&data->tx_queue)) != NULL) {
		ti_cc14xx_fail_container_locked(
			dev, CONTAINER_OF(node, struct ti_cc14xx_container, node));
	}
	atomic_clear(&data->stream_pending);
	data->capture_time_cb = NULL;
	data->time_sync_pending = false;
}

void ti_cc14xx_on_cs_deassert(const struct device *dev, struct ti_cc14xx_container *tx)
{
	struct ti_cc14xx_data *data = dev->data;
	ti_cc14xx_callback_t cb = NULL;
	k_spinlock_key_t key;

	if (!ti_cc14xx_host_active(data) || (tx == NULL) || !tx->has_time_req) {
		return;
	}

	/* The TRX samples its time at the deassert ending the get-time transaction */
	key = k_spin_lock(&data->lock);
	cb = data->capture_time_cb;
	data->capture_time_cb = NULL;
	k_spin_unlock(&data->lock, key);

	if (cb != NULL) {
		cb(dev, NULL, NULL, TI_CC14XX_EVT_CAPTURE_HOST_TIME, data->user_data);
	}
}

/* The TRX must keep room for the answers too, unless it reports the 4-bit maximum */
static bool ti_cc14xx_trx_has_room(struct ti_cc14xx_data *data, uint16_t blocks)
{
	return (data->free_trx_blocks >= TI_CC14XX_MAX_TRX_BLOCKS) ||
	       (data->free_trx_blocks >= blocks);
}

/*
 * Send the next fragment of a stream, up to its limit. The API thread and the
 * SPI worker both send fragments, so the position only moves under the lock,
 * in the same critical section that queues the fragment for transmission.
 *
 * Returns 1 when a fragment was queued, 0 when the stream is sent up to its
 * limit, or a negative errno.
 */
static int ti_cc14xx_send_fragment(const struct device *dev, uint8_t id, bool wait)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_req_stream_store *r;
	struct ti_cc14xx_status_map *map;
	struct ti_cc14xx_container *c;
	struct ti_cc14xx_stream *s;
	k_spinlock_key_t key;
	uint8_t len = sizeof(*r) + TI_CC14XX_STREAM_CHUNK;
	uint16_t index;
	uint8_t n;
	bool md;

	if (wait && (ti_cc14xx_wait_maps(dev, 1U) < 0)) {
		return -ENOMEM;
	}
	c = wait ? ti_cc14xx_wait_container(dev, len) : ti_cc14xx_get_container(dev, len);
	if (c == NULL) {
		return -ENOMEM;
	}
	map = ti_cc14xx_get_status_map(dev);
	if (map == NULL) {
		ti_cc14xx_cancel_container(dev, c);
		LOG_DBG("%s: no status map for stream %u", dev->name, id);
		return -ENOMEM;
	}

	key = k_spin_lock(&data->lock);
	s = ti_cc14xx_resolve_stream(dev, id);
	if ((s == NULL) || (s->rx_buf != NULL) || (s->index >= s->limit)) {
		ti_cc14xx_free_status_map_locked(map);
		k_spin_unlock(&data->lock, key);
		ti_cc14xx_cancel_container(dev, c);
		return 0;
	}

	index = s->index;
	n = MIN(TI_CC14XX_STREAM_CHUNK, s->limit - index);
	r = ti_cc14xx_next_request(c, sizeof(*r) + n);
	__ASSERT_NO_MSG(r != NULL);
	memcpy(r->data, &s->data[index], n);
	md = (s->len != (index + n));
	r->header.request = TI_CC14XX_REQ_STREAM_STORE;
	r->header.len = sizeof(*r) + n;
	if ((s->type == TI_CC14XX_STREAM_TX) || (s->type == TI_CC14XX_STREAM_TX_START)) {
		r->start = (index == 0U);
	} else {
		r->start = 0U;
	}
	if ((s->type == TI_CC14XX_STREAM_TX) || (s->type == TI_CC14XX_STREAM_TX_END)) {
		r->md = md;
	} else {
		/* A continuous stream ends only with its last continuation */
		r->md = 1U;
	}
	r->retention = s->retention;
	r->stream_id = id;

	map->req = TI_CC14XX_REQ_STREAM_STORE;
	map->md = md;
	map->id = id;
	map->cb = s->cb;
	map->ctx = s->data;
	map->events = s->events;
	sys_slist_append(&c->maps, &map->node);

	s->index = index + n;
	ti_cc14xx_send_container_locked(dev, c);
	k_spin_unlock(&data->lock, key);

	LOG_DBG("%s: stream %u fragment at %u of %u", dev->name, id, index, n);

	return 1;
}

/* Called on the SPI worker for the streams the TRX asked to continue */
void ti_cc14xx_send_streams(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;

	for (uint8_t id = 0U; id < TI_CC14XX_MAX_STREAMS; id++) {
		int ret;

		if (!atomic_test_bit(&data->stream_pending, id)) {
			continue;
		}
		do {
			ret = ti_cc14xx_send_fragment(dev, id, false);
		} while (ret > 0);
		if (ret == 0) {
			atomic_clear_bit(&data->stream_pending, id);
		}
		/* On -ENOMEM the next transfer completion retries */
	}
}

static void ti_cc14xx_stream_work(struct k_work *work)
{
	struct ti_cc14xx_data *data = CONTAINER_OF(work, struct ti_cc14xx_data, stream_work);

	if (ti_cc14xx_host_active(data)) {
		ti_cc14xx_send_streams(data->dev);
	}
}

/*
 * Number of bytes of a stream to send now; the TRX asks for the rest. Returns
 * -ENOMEM when the TRX has no room for them.
 */
static int ti_cc14xx_stream_limit(const struct device *dev, uint8_t id, uint16_t len,
				  uint8_t retention, bool start)
{
	struct ti_cc14xx_data *data = dev->data;
	uint16_t limit = len;

	if (retention == TI_CC14XX_RETENTION_FLUSH_STREAMING) {
		limit = MIN(len, 2U * TI_CC14XX_STREAM_CHUNK);
	} else if ((retention == TI_CC14XX_RETENTION_FLUSH_STREAMING_CONTINUOUS) && start) {
		limit = MIN(len, 3U * TI_CC14XX_STREAM_CHUNK);
	}

	if (!ti_cc14xx_trx_has_room(data, DIV_ROUND_UP(limit, TI_CC14XX_STREAM_CHUNK) + 2U)) {
		LOG_ERR("%s: no room on the TRX for stream %u (%d)", dev->name, id, -ENOMEM);
		return -ENOMEM;
	}

	return limit;
}

/* Send the part of a stream that may go now, in order before later requests */
static int ti_cc14xx_send_stream_start(const struct device *dev, uint8_t id)
{
	int ret;

	do {
		ret = ti_cc14xx_send_fragment(dev, id, true);
	} while (ret > 0);
	if (ret < 0) {
		LOG_ERR("%s: no buffer for stream %u (%d)", dev->name, id, ret);
	}

	return ret;
}

static void ti_cc14xx_teardown(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	sys_snode_t *node;
	k_spinlock_key_t key;

	ti_cc14xx_spi_close(dev);

	key = k_spin_lock(&data->lock);
	while ((node = sys_slist_get(&data->status_queue)) != NULL) {
		ti_cc14xx_free_status_map_locked(
			CONTAINER_OF(node, struct ti_cc14xx_status_map, node));
	}
	while ((node = sys_slist_get(&data->tx_queue)) != NULL) {
		ti_cc14xx_free_container_locked(
			dev, CONTAINER_OF(node, struct ti_cc14xx_container, node));
	}
	atomic_clear(&data->stream_pending);
	data->capture_time_cb = NULL;
	data->time_sync_pending = false;
	data->wake_tx = NULL;
	data->wake_wait = false;
	data->open_pending = false;
	k_spin_unlock(&data->lock, key);
}

int ti_cc14xx_open(const struct device *dev, ti_cc14xx_callback_t general_cb, void *user_data)
{
	struct ti_cc14xx_data *data = dev->data;
	const struct ti_cc14xx_req_config_list req = {0};
	const struct ti_cc14xx_status_map tmpl = {
		.req = TI_CC14XX_REQ_CONFIG_LIST,
		.id = TI_CC14XX_RESERVED_ID,
	};
	int ret;

	if (general_cb == NULL) {
		return -EINVAL;
	}
	if (k_is_in_isr() || ti_cc14xx_on_worker(data)) {
		LOG_ERR("%s: open from a callback or an ISR (%d)", dev->name, -EWOULDBLOCK);
		return -EWOULDBLOCK;
	}
	if (!atomic_cas(&data->state, TI_CC14XX_STATE_CLOSED, TI_CC14XX_STATE_OPENING)) {
		return -EALREADY;
	}

	/* Closed: the SPI worker and the interrupt do not touch the state below */
	data->general_cb = general_cb;
	data->user_data = user_data;
	data->capture_time_cb = NULL;
	data->time_sync_pending = false;
	data->wake_tx = NULL;
	data->wake_wait = false;
	data->link_down = false;
	data->loss_reported = false;
	data->free_tx_containers = MIN(TI_CC14XX_NUM_CONTAINERS / 2U, TI_CC14XX_MAX_TX_CONTAINERS);
	data->map_index = 0U;
	ARRAY_FOR_EACH(data->maps, i) {
		data->maps[i].req = TI_CC14XX_REQ_INVALID;
	}
	sys_slist_init(&data->status_queue);
	sys_slist_init(&data->tx_queue);
	ti_cc14xx_reset_link_locked(data);
	ti_cc14xx_clear_registry_locked(dev, false);
	data->open_err = 0;
	data->open_remaining = 0U;
	k_sem_reset(&data->open_sem);

	ret = ti_cc14xx_spi_open(dev);
	if (ret < 0) {
		goto fail;
	}

	data->open_pending = true;
	ret = ti_cc14xx_queue_req(dev, &req, sizeof(req), &tmpl);
	if (ret < 0) {
		LOG_ERR("%s: config list request failed (%d)", dev->name, ret);
		goto fail;
	}

	if (k_sem_take(&data->open_sem, K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS)) != 0) {
		ret = -ETIMEDOUT;
		LOG_ERR("%s: no answer from the TRX (%d)", dev->name, ret);
		goto fail;
	}
	if (data->open_err < 0) {
		ret = data->open_err;
		LOG_ERR("%s: config list rejected (%d)", dev->name, ret);
		goto fail;
	}

	atomic_set(&data->state, TI_CC14XX_STATE_OPEN);
	LOG_DBG("%s: open", dev->name);

	return 0;

fail:
	ti_cc14xx_teardown(dev);
	atomic_set(&data->state, TI_CC14XX_STATE_CLOSED);

	return ret;
}

int ti_cc14xx_close(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;

	if (k_is_in_isr() || ti_cc14xx_on_worker(data)) {
		LOG_ERR("%s: close from a callback or an ISR (%d)", dev->name, -EWOULDBLOCK);
		return -EWOULDBLOCK;
	}
	if (!atomic_cas(&data->state, TI_CC14XX_STATE_OPEN, TI_CC14XX_STATE_CLOSING)) {
		return -EALREADY;
	}

	/* Wait for the API call in progress; each one is bounded by the timeout */
	(void)k_sem_take(&data->api_sem, K_FOREVER);
	ti_cc14xx_teardown(dev);
	k_sem_give(&data->api_sem);
	atomic_set(&data->state, TI_CC14XX_STATE_CLOSED);
	LOG_DBG("%s: closed", dev->name);

	return 0;
}

int ti_cc14xx_register_rx_stream(const struct device *dev, uint8_t id, uint8_t *buf, uint16_t len,
				 ti_cc14xx_callback_t cb, uint64_t events)
{
	int ret;

	if ((buf == NULL) || (len == 0U) || (id >= TI_CC14XX_MAX_STREAMS)) {
		LOG_ERR("%s: bad RX stream %u (%d)", dev->name, id, -EINVAL);
		return -EINVAL;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}
	ti_cc14xx_register_stream(dev, id, NULL, buf, len, 0U, TI_CC14XX_RETENTION_FLUSH_NEVER,
				  TI_CC14XX_STREAM_RX, cb, events);
	ti_cc14xx_exit(dev);

	return ret;
}

static int ti_cc14xx_queue_config(const struct device *dev, uint8_t id, const uint8_t *buf,
				  uint16_t len, uint32_t reference, ti_cc14xx_callback_t cb,
				  uint64_t events, bool *sent)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key;
	uint32_t gen;

	*sent = false;

	key = k_spin_lock(&data->lock);
	gen = ++data->cfg_gen;
	k_spin_unlock(&data->lock, key);

	for (uint16_t i = 0U; i < len;) {
		uint8_t n = MIN(len - i, TI_CC14XX_CONFIG_CHUNK);
		struct ti_cc14xx_req_config_store *r;
		struct ti_cc14xx_container *c;
		struct ti_cc14xx_status_map tmpl;
		int ret;

		ret = ti_cc14xx_wait_maps(dev, 1U);
		if (ret < 0) {
			return ret;
		}
		c = ti_cc14xx_wait_container(dev, sizeof(*r) + n);
		if (c == NULL) {
			return -ENOMEM;
		}
		r = ti_cc14xx_next_request(c, sizeof(*r) + n);
		if (r == NULL) {
			ti_cc14xx_cancel_container(dev, c);
			return -ENOMEM;
		}
		memcpy(r->data, &buf[i], n);
		r->header.request = TI_CC14XX_REQ_CONFIG_STORE;
		r->header.len = sizeof(*r) + n;
		r->start = (i == 0U);
		r->md = (len != (i + n));
		r->config_id = id;
		r->reference = reference;

		tmpl = (struct ti_cc14xx_status_map){
			.req = TI_CC14XX_REQ_CONFIG_STORE,
			.md = r->md,
			.id = id,
			.cb = cb,
			.ctx = buf,
			/* A rejected fragment is always reported, as the registry does */
			.events = events | TI_CC14XX_EVT_LAST_STATUS_ERROR,
			.gen = gen,
		};
		ret = ti_cc14xx_add_map(dev, c, &tmpl);
		if (ret < 0) {
			ti_cc14xx_cancel_container(dev, c);
			return ret;
		}

		key = k_spin_lock(&data->lock);
		if (!*sent) {
			/* Registered with the first fragment, before any answer can come */
			ti_cc14xx_register_config_locked(dev, id, buf, len, reference, false, cb,
							 events);
			data->configs[id].gen = gen;
		}
		ti_cc14xx_send_container_locked(dev, c);
		k_spin_unlock(&data->lock, key);
		*sent = true;
		i += n;
	}

	return 0;
}

int ti_cc14xx_store_config(const struct device *dev, uint8_t id, const uint8_t *buf, uint16_t len,
			   uint32_t reference, bool force, ti_cc14xx_callback_t cb, uint64_t events)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_cfg_entry *cfg;
	k_spinlock_key_t key;
	bool exists;
	bool sent;
	int ret;

	if ((buf == NULL) || (len == 0U) || ((len % sizeof(uint32_t)) != 0U) ||
	    (id >= TI_CC14XX_MAX_CONFIGS)) {
		LOG_ERR("%s: bad config %u (%d)", dev->name, id, -EINVAL);
		return -EINVAL;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	key = k_spin_lock(&data->lock);
	cfg = ti_cc14xx_resolve_config(dev, id);
	exists = (cfg != NULL) && (cfg->reference == reference);
	k_spin_unlock(&data->lock, key);
	if (exists && !force) {
		ret = -EALREADY;
		goto out;
	}

	if (!ti_cc14xx_trx_has_room(data, DIV_ROUND_UP(len, TI_CC14XX_CONFIG_CHUNK) + 1U)) {
		ret = -ENOMEM;
		LOG_ERR("%s: no room on the TRX for config %u (%d)", dev->name, id, ret);
		goto out;
	}

	LOG_DBG("%s: storing config %u, %u bytes", dev->name, id, len);
	ret = ti_cc14xx_queue_config(dev, id, buf, len, reference, cb, events, &sent);
	if ((ret < 0) && sent) {
		/* Part of the new config went out: the TRX holds neither config now */
		key = k_spin_lock(&data->lock);
		data->configs[id].id = TI_CC14XX_RESERVED_ID;
		k_spin_unlock(&data->lock, key);
	}
	if (ret < 0) {
		LOG_ERR("%s: config %u store failed (%d)", dev->name, id, ret);
	}

out:
	ti_cc14xx_exit(dev);

	return ret;
}

int ti_cc14xx_store_stream(const struct device *dev, uint8_t id, const uint8_t *buf, uint16_t len,
			   enum ti_cc14xx_stream_retention retention, ti_cc14xx_callback_t cb,
			   uint64_t events)
{
	uint8_t type = TI_CC14XX_STREAM_TX;
	int ret;

	if ((buf == NULL) || (len == 0U) || (id >= TI_CC14XX_MAX_STREAMS)) {
		LOG_ERR("%s: bad stream %u (%d)", dev->name, id, -EINVAL);
		return -EINVAL;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	if (retention == TI_CC14XX_RETENTION_FLUSH_STREAMING_CONTINUOUS) {
		type = TI_CC14XX_STREAM_TX_START;
	}
	ret = ti_cc14xx_stream_limit(dev, id, len, retention, true);
	if (ret >= 0) {
		/* A new store restarts the stream on the TRX, from its first byte */
		ti_cc14xx_register_stream(dev, id, buf, NULL, len, ret, retention, type, cb,
					  events);
		ret = ti_cc14xx_send_stream_start(dev, id);
	}
	ti_cc14xx_exit(dev);

	return ret;
}

int ti_cc14xx_continue_stream(const struct device *dev, uint8_t id, const uint8_t *buf,
			      uint16_t len, bool end_stream)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_stream saved = {0};
	struct ti_cc14xx_stream *s;
	k_spinlock_key_t key;
	int ret;

	if ((buf == NULL) || (len == 0U) || (id >= TI_CC14XX_MAX_STREAMS)) {
		LOG_ERR("%s: bad stream %u (%d)", dev->name, id, -EINVAL);
		return -EINVAL;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	ret = ti_cc14xx_stream_limit(dev, id, len, TI_CC14XX_RETENTION_FLUSH_STREAMING_CONTINUOUS,
				     false);
	if (ret < 0) {
		goto out;
	}

	key = k_spin_lock(&data->lock);
	s = ti_cc14xx_resolve_stream(dev, id);
	if ((s == NULL) || (s->type != TI_CC14XX_STREAM_TX_CONT)) {
		ret = -EINVAL;
	} else if ((s->index < s->len) || atomic_test_bit(&data->stream_pending, id)) {
		/* The previous part is still being sent */
		ret = -EBUSY;
	} else {
		saved = *s;
		s->data = buf;
		s->len = len;
		s->limit = ret;
		s->index = 0U;
		s->type = end_stream ? TI_CC14XX_STREAM_TX_END : TI_CC14XX_STREAM_TX_CONT;
		ret = 0;
	}
	k_spin_unlock(&data->lock, key);
	if (ret < 0) {
		LOG_ERR("%s: stream %u cannot continue (%d)", dev->name, id, ret);
		goto out;
	}

	ret = ti_cc14xx_send_stream_start(dev, id);
	if (ret < 0) {
		/* Nothing of this part was queued: the caller can try it again */
		key = k_spin_lock(&data->lock);
		s = ti_cc14xx_resolve_stream(dev, id);
		if ((s != NULL) && (s->data == buf) && (s->index == 0U)) {
			*s = saved;
		}
		k_spin_unlock(&data->lock, key);
	}

out:
	ti_cc14xx_exit(dev);

	return ret;
}

/* Put back the slots of records dropped with a cancelled container */
static void ti_cc14xx_restore_cmds(const struct device *dev, const struct ti_cc14xx_cmd *saved,
				   uint32_t slots)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	for (uint8_t i = 0U; i < TI_CC14XX_MAX_COMMANDS; i++) {
		if ((slots & BIT(i)) != 0U) {
			data->cmds[i] = saved[i];
		}
	}
	k_spin_unlock(&data->lock, key);
}

static int ti_cc14xx_queue_cmds(const struct device *dev,
				const struct ti_cc14xx_req_cmd_store *cmds, uint8_t num_cmds,
				const struct ti_cc14xx_req_cmd_store *cmd_to_submit,
				ti_cc14xx_callback_t cb, uint64_t events)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_cmd saved[TI_CC14XX_MAX_COMMANDS];
	struct ti_cc14xx_container *c = NULL;
	struct ti_cc14xx_status_map tmpl;
	struct ti_cc14xx_cmd *submit;
	/* Slots stored by records in c, which is not sent yet */
	uint32_t unsent = 0U;
	k_spinlock_key_t key;
	int ret;

	for (uint8_t i = 0U; i < num_cmds; i++) {
		if (cmds[i].slot >= TI_CC14XX_MAX_COMMANDS) {
			return -EINVAL;
		}
	}
	if ((cmd_to_submit != NULL) && (cmd_to_submit->slot >= TI_CC14XX_MAX_COMMANDS)) {
		return -EINVAL;
	}
	if (num_cmds > TI_CC14XX_MAX_COMMANDS) {
		return -EINVAL;
	}
	if (cmd_to_submit != NULL) {
		/* The slot to submit must hold a command, or get one from this call */
		key = k_spin_lock(&data->lock);
		submit = ti_cc14xx_resolve_cmd(dev, cmd_to_submit->slot);
		k_spin_unlock(&data->lock, key);
		for (uint8_t i = 0U; (submit == NULL) && (i < num_cmds); i++) {
			if (cmds[i].slot == cmd_to_submit->slot) {
				submit = &data->cmds[cmds[i].slot];
			}
		}
		if (submit == NULL) {
			return -EINVAL;
		}
	}

	ret = ti_cc14xx_wait_maps(dev, num_cmds + ((cmd_to_submit != NULL) ? 1U : 0U));
	if (ret < 0) {
		return ret;
	}

	/* Only this call stores commands, so the copy stays current until it returns */
	memcpy(saved, data->cmds, sizeof(saved));

	for (uint8_t i = 0U; i < num_cmds;) {
		const struct ti_cc14xx_req_cmd_store *cmd = &cmds[i];
		struct ti_cc14xx_req_cmd_store *r;

		if (c == NULL) {
			c = ti_cc14xx_wait_container(dev, sizeof(*r));
			if (c == NULL) {
				return -ENOMEM;
			}
		}

		r = ti_cc14xx_next_request(c, sizeof(*r));
		if (r == NULL) {
			/* This container is full: send it and continue in a new one */
			ti_cc14xx_send_container(dev, c);
			c = NULL;
			unsent = 0U;
			continue;
		}

		LOG_DBG("%s: storing command in slot %u", dev->name, cmd->slot);
		memcpy(r, cmd, sizeof(*r));
		r->header.len = sizeof(*r);
		r->header.request = TI_CC14XX_REQ_CMD_STORE;

		tmpl = (struct ti_cc14xx_status_map){
			.req = TI_CC14XX_REQ_CMD_STORE,
			.id = cmd->slot,
			.cb = cb,
			.ctx = cmd,
			.events = events | TI_CC14XX_EVT_LAST_STATUS_ERROR,
		};
		ret = ti_cc14xx_add_map(dev, c, &tmpl);
		if (ret < 0) {
			goto fail;
		}

		/*
		 * The record leaves with the container, so no answer can come
		 * before this. The lock keeps a status of the old command in the
		 * slot from reading a half written entry.
		 */
		key = k_spin_lock(&data->lock);
		data->cmds[cmd->slot] = (struct ti_cc14xx_cmd){
			.slot = cmd->slot,
			.cb = cb,
			.events = tmpl.events,
			.store = cmd,
		};
		k_spin_unlock(&data->lock, key);
		unsent |= BIT(cmd->slot);
		i++;
	}

	if (cmd_to_submit != NULL) {
		struct ti_cc14xx_req_cmd_submit *r = NULL;

		if (c != NULL) {
			r = ti_cc14xx_next_request(c, sizeof(*r));
			if (r == NULL) {
				ti_cc14xx_send_container(dev, c);
				c = NULL;
				unsent = 0U;
			}
		}
		if (c == NULL) {
			c = ti_cc14xx_wait_container(dev, sizeof(*r));
			if (c == NULL) {
				return -ENOMEM;
			}
			r = ti_cc14xx_next_request(c, sizeof(*r));
			if (r == NULL) {
				ret = -ENOMEM;
				goto fail;
			}
		}

		LOG_DBG("%s: submitting command in slot %u", dev->name, cmd_to_submit->slot);
		r->header.len = sizeof(*r);
		r->header.request = TI_CC14XX_REQ_CMD_SUBMIT;
		r->slot = cmd_to_submit->slot;

		tmpl = (struct ti_cc14xx_status_map){
			.req = TI_CC14XX_REQ_CMD_SUBMIT,
			.id = cmd_to_submit->slot,
			.cb = cb,
		};
		/* Report the command that the slot holds now */
		key = k_spin_lock(&data->lock);
		submit = ti_cc14xx_resolve_cmd(dev, cmd_to_submit->slot);
		if (submit != NULL) {
			tmpl.ctx = submit->store;
			tmpl.events = submit->events;
		}
		k_spin_unlock(&data->lock, key);
		ret = ti_cc14xx_add_map(dev, c, &tmpl);
		if (ret < 0) {
			goto fail;
		}
	}

	if (c != NULL) {
		ti_cc14xx_send_container(dev, c);
	}

	return 0;

fail:
	/* Records already sent stay stored on the TRX; the cancelled ones do not */
	ti_cc14xx_cancel_container(dev, c);
	ti_cc14xx_restore_cmds(dev, saved, unsent);

	return ret;
}

int ti_cc14xx_store_cmds(const struct device *dev, const struct ti_cc14xx_req_cmd_store *cmds,
			 uint8_t num_cmds, const struct ti_cc14xx_req_cmd_store *cmd_to_submit,
			 ti_cc14xx_callback_t cb, uint64_t events)
{
	int ret;

	if ((cmds == NULL) && (num_cmds > 0U)) {
		return -EINVAL;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}
	ret = ti_cc14xx_queue_cmds(dev, cmds, num_cmds, cmd_to_submit, cb, events);
	ti_cc14xx_exit(dev);
	if (ret < 0) {
		LOG_ERR("%s: command store failed (%d)", dev->name, ret);
	}

	return ret;
}

static int ti_cc14xx_cmd_req(const struct device *dev, uint8_t slot, uint8_t type, const void *req,
			     uint8_t len)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_status_map tmpl = {
		.req = type,
		.id = slot,
	};
	struct ti_cc14xx_cmd *cmd;
	k_spinlock_key_t key;
	int ret;

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	key = k_spin_lock(&data->lock);
	cmd = ti_cc14xx_resolve_cmd(dev, slot);
	if (cmd != NULL) {
		tmpl.cb = cmd->cb;
		tmpl.ctx = cmd->store;
		tmpl.events = cmd->events;
	}
	k_spin_unlock(&data->lock, key);

	ret = (cmd != NULL) ? ti_cc14xx_queue_req(dev, req, len, &tmpl) : -EINVAL;
	ti_cc14xx_exit(dev);
	if (ret < 0) {
		LOG_ERR("%s: request %u for slot %u failed (%d)", dev->name, type, slot, ret);
	}

	return ret;
}

int ti_cc14xx_submit_cmd(const struct device *dev, uint8_t slot)
{
	const struct ti_cc14xx_req_cmd_submit req = {
		.slot = slot,
	};

	return ti_cc14xx_cmd_req(dev, slot, TI_CC14XX_REQ_CMD_SUBMIT, &req, sizeof(req));
}

int ti_cc14xx_stop_cmd(const struct device *dev, uint8_t slot, enum ti_cc14xx_stop_type stop_type)
{
	const struct ti_cc14xx_req_cmd_stop req = {
		.slot = slot,
		.stop_type = stop_type,
	};

	return ti_cc14xx_cmd_req(dev, slot, TI_CC14XX_REQ_CMD_STOP, &req, sizeof(req));
}

int ti_cc14xx_persist_config(const struct device *dev, uint8_t id)
{
	const struct ti_cc14xx_req_config_persist req = {
		.config_id = id,
	};
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_status_map tmpl = {
		.req = TI_CC14XX_REQ_CONFIG_PERSIST,
		.id = id,
	};
	struct ti_cc14xx_cfg_entry *cfg;
	k_spinlock_key_t key;
	int ret;

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	key = k_spin_lock(&data->lock);
	cfg = ti_cc14xx_resolve_config(dev, id);
	if (cfg != NULL) {
		tmpl.cb = cfg->cb;
		tmpl.ctx = cfg->data;
		tmpl.events = cfg->events;
		tmpl.gen = cfg->gen;
	}
	k_spin_unlock(&data->lock, key);

	ret = (cfg != NULL) ? ti_cc14xx_queue_req(dev, &req, sizeof(req), &tmpl) : -EINVAL;
	ti_cc14xx_exit(dev);
	if (ret < 0) {
		LOG_ERR("%s: config %u persist failed (%d)", dev->name, id, ret);
	}

	return ret;
}

int ti_cc14xx_ping(const struct device *dev, uint8_t ping_data, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_ping req = {
		.ping_data = ping_data,
	};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_PING, 0U, cb);
}

int ti_cc14xx_start_time_sync(const struct device *dev, ti_cc14xx_callback_t cb)
{
	struct ti_cc14xx_data *data = dev->data;
	const struct ti_cc14xx_req_util_get_time req = {0};
	k_spinlock_key_t key;
	uint32_t gen;
	int ret;

	/* One capture at a time: a second call must not take the first one's edge */
	key = k_spin_lock(&data->lock);
	if (data->time_sync_pending) {
		k_spin_unlock(&data->lock, key);
		LOG_ERR("%s: time sync already running (%d)", dev->name, -EBUSY);
		return -EBUSY;
	}
	/* Until the TRX time is reported, not only until the capture */
	data->time_sync_pending = true;
	/* No deadline while the request waits for its turn and for buffers */
	data->time_sync_end = sys_timepoint_calc(K_FOREVER);
	gen = ++data->time_sync_gen;
	data->capture_time_cb = cb;
	k_spin_unlock(&data->lock, key);

	ret = ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_TIME, 0U, cb);

	key = k_spin_lock(&data->lock);
	if (ret < 0) {
		data->capture_time_cb = NULL;
		data->time_sync_pending = false;
	} else if (data->time_sync_pending && (data->time_sync_gen == gen)) {
		/*
		 * The request is queued: no answer in time from here on means the
		 * link is lost, which also ends this sync. A callback may already
		 * have started the next sync, which then arms its own deadline.
		 */
		data->time_sync_end = sys_timepoint_calc(K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));
		(void)k_work_reschedule_for_queue(&data->workq, &data->lost_work,
						  K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));
	}
	k_spin_unlock(&data->lock, key);

	return ret;
}

int ti_cc14xx_get_rssi(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_get_rssi req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_RSSI, 0U, cb);
}

int ti_cc14xx_get_version(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_get_version req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_INFO_VERSION, 0U, cb);
}

int ti_cc14xx_get_mac_uuid(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_get_mac_uuid req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_INFO_MAC_UUID, 0U, cb);
}

int ti_cc14xx_get_device_info(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_get_device req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_INFO_DEVICE, 0U, cb);
}

int ti_cc14xx_enter_ssbl(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_enter_ssbl req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_ENTER_SSBL, 0U, cb);
}

int ti_cc14xx_set_power_mode(const struct device *dev, enum ti_cc14xx_power_mode mode,
			     ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_power_mode req = {
		.mode = mode,
	};

	/* The status map keeps the mode, so a granted shutdown can drop the registry */
	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_POWER_MODE, mode, cb);
}

int ti_cc14xx_wake(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_container *c;
	k_timepoint_t end;
	k_spinlock_key_t key;
	bool sent;
	bool ok;
	int ret;

	/* The wait for the TRX to boot cannot run in an ISR or stall the SPI worker */
	if (k_is_in_isr() || ti_cc14xx_on_worker(dev->data)) {
		LOG_ERR("%s: wake from a callback or an ISR (%d)", dev->name, -EWOULDBLOCK);
		return -EWOULDBLOCK;
	}

	ret = ti_cc14xx_enter(dev);
	if (ret < 0) {
		return ret;
	}

	c = ti_cc14xx_wait_container(dev, 0U);
	if (c == NULL) {
		ret = -ENOMEM;
		LOG_ERR("%s: wake failed (%d)", dev->name, ret);
		goto out;
	}

	/* Asserting CS wakes the TRX; it then boots as after a reset */
	key = k_spin_lock(&data->lock);
	data->wake_tx = c;
	data->wake_ok = false;
	data->wake_wait = true;
	ti_cc14xx_send_container_locked(dev, c);
	k_spin_unlock(&data->lock, key);

	/* Another device can hold the bus, so wait for the transfer of this block */
	end = sys_timepoint_calc(K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));
	for (;;) {
		key = k_spin_lock(&data->lock);
		sent = !data->wake_wait;
		ok = data->wake_ok;
		if (!sent && sys_timepoint_expired(end)) {
			if ((sys_slist_peek_tail(&data->tx_queue) == &c->node) &&
			    sys_slist_is_empty(&c->maps)) {
				/* Still waiting for the bus: take it back, with its TID */
				(void)sys_slist_find_and_remove(&data->tx_queue, &c->node);
				data->tid_tx = (data->tid_tx == TI_CC14XX_TID_FIRST)
						       ? TI_CC14XX_TID_LAST
						       : (data->tid_tx - 1U);
				data->wake_tx = NULL;
				data->wake_wait = false;
				ti_cc14xx_free_container_locked(dev, c);
			} else {
				/*
				 * It cannot be taken back, so the TRX may wake with no
				 * call that waits for its boot. The link ends here: the
				 * worker sends nothing more and reports the loss.
				 */
				data->link_down = true;
				(void)k_work_reschedule_for_queue(&data->workq, &data->lost_work,
								  K_NO_WAIT);
			}
			k_spin_unlock(&data->lock, key);
			ret = -ETIMEDOUT;
			LOG_ERR("%s: wake not sent (%d)", dev->name, ret);
			goto out;
		}
		k_spin_unlock(&data->lock, key);
		if (sent) {
			break;
		}
		k_sleep(K_TICKS(1));
	}
	if (!ok) {
		ret = -EIO;
		LOG_ERR("%s: wake transfer failed (%d)", dev->name, ret);
		goto out;
	}
	k_msleep(TI_CC14XX_BOOT_DELAY_MS);
	ti_cc14xx_reset_link(dev);

out:
	ti_cc14xx_exit(dev);

	return ret;
}

int ti_cc14xx_erase_nv(const struct device *dev, ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_nv_erase req = {0};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_NV_ERASE, 0U, cb);
}

int ti_cc14xx_set_rf_mode(const struct device *dev, enum ti_cc14xx_rf_mode rf_mode,
			  ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_util_rf_mode req = {
		.mode = rf_mode,
	};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_UTIL_RF_MODE, 0U, cb);
}

int ti_cc14xx_dio_setup(const struct device *dev, const struct ti_cc14xx_dio_config *dio_config,
			ti_cc14xx_callback_t cb)
{
	struct ti_cc14xx_req_dio_setup req = {0};

	if (dio_config == NULL) {
		return -EINVAL;
	}
	req.dio_config = *dio_config;

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_DIO_SETUP, 0U, cb);
}

int ti_cc14xx_store_device_config(const struct device *dev,
				  const struct ti_cc14xx_device_config *device_config,
				  ti_cc14xx_callback_t cb)
{
	struct ti_cc14xx_req_device_config_store req = {0};

	if (device_config == NULL) {
		return -EINVAL;
	}
	req.data = *device_config;

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_DEVICE_CONFIG_STORE, 0U,
				  cb);
}

int ti_cc14xx_persist_device_config(const struct device *dev, bool allow_replace,
				    ti_cc14xx_callback_t cb)
{
	const struct ti_cc14xx_req_device_config_persist req = {
		.allow_replace = allow_replace ? 1U : 0U,
	};

	return ti_cc14xx_util_req(dev, &req, sizeof(req), TI_CC14XX_REQ_DEVICE_CONFIG_PERSIST, 0U,
				  cb);
}

static int ti_cc14xx_init(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	int ret;

	data->dev = dev;
	atomic_set(&data->state, TI_CC14XX_STATE_CLOSED);
	k_sem_init(&data->open_sem, 0, 1);
	k_sem_init(&data->api_sem, 1, 1);

	ret = k_mem_slab_init(&data->slab, data->pool, sizeof(data->pool[0]),
			      ARRAY_SIZE(data->pool));
	if (ret < 0) {
		LOG_ERR("%s: buffer pool setup failed (%d)", dev->name, ret);
		return ret;
	}

	k_work_init(&data->stream_work, ti_cc14xx_stream_work);
	k_work_init_delayable(&data->lost_work, ti_cc14xx_lost_work);

	ret = ti_cc14xx_spi_init(dev);
	if (ret < 0) {
		return ret;
	}

	LOG_DBG("%s: ready", dev->name);

	return 0;
}

/*
 * CS stays asserted between the two reads of a transaction and the bus stays
 * locked until spi_release(), so other devices on the bus cannot interleave.
 */
#define TI_CC14XX_SPI_OPERATION                                                                    \
	(SPI_OP_MODE_MASTER | SPI_TRANSFER_MSB | SPI_WORD_SET(8) | SPI_HOLD_ON_CS | SPI_LOCK_ON)

#define TI_CC14XX_DEFINE(inst)                                                                     \
	BUILD_ASSERT(DT_SPI_DEV_HAS_CS_GPIOS(DT_DRV_INST(inst)),                                   \
		     "ti,cc14xx-trx needs a cs-gpios entry on its SPI bus");                       \
                                                                                                   \
	static K_THREAD_STACK_DEFINE(ti_cc14xx_stack_##inst, CONFIG_TI_CC14XX_SPI_STACK_SIZE);     \
                                                                                                   \
	static struct ti_cc14xx_data ti_cc14xx_data_##inst;                                        \
                                                                                                   \
	static const struct ti_cc14xx_config ti_cc14xx_config_##inst = {                           \
		.spi = SPI_DT_SPEC_INST_GET(inst, TI_CC14XX_SPI_OPERATION),                        \
		.reset_gpio = GPIO_DT_SPEC_INST_GET(inst, reset_gpios),                            \
		.int_gpio = GPIO_DT_SPEC_INST_GET(inst, trx_host_spi_int_gpios),                   \
		.stack = ti_cc14xx_stack_##inst,                                                   \
		.stack_size = K_THREAD_STACK_SIZEOF(ti_cc14xx_stack_##inst),                       \
	};                                                                                         \
                                                                                                   \
	DEVICE_DT_INST_DEFINE(inst, ti_cc14xx_init, NULL, &ti_cc14xx_data_##inst,                  \
			      &ti_cc14xx_config_##inst, POST_KERNEL,                               \
			      CONFIG_TI_CC14XX_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(TI_CC14XX_DEFINE)
