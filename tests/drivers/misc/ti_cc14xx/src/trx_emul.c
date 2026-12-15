/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Emulated TI CC14xx transceiver on the SPI emulator. It checks every block
 * from the host and answers each request with a last status record, as the
 * transceiver firmware does.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>

#include "trx_emul.h"

#define HDR_LEN  sizeof(union ti_cc14xx_transaction_header)
#define CRC_LEN  2U
#define MAX_TLEN (TI_CC14XX_SPI_BLOCK_SIZE - HDR_LEN - CRC_LEN)
#define OUT_LEN  2048U

struct trx_emul_cfg {
	struct gpio_dt_spec int_gpio;
};

struct trx_emul_data {
	struct k_spinlock lock;
	struct trx_emul_stats stats;
	uint8_t status[128];
	/* Answer records not sent yet */
	uint8_t out[OUT_LEN];
	size_t out_len;
	/* Block being clocked out to the host */
	uint8_t blk[TI_CC14XX_SPI_BLOCK_SIZE];
	size_t blk_len;
	size_t blk_pos;
	uint8_t expect_tid;
	uint8_t tid_tx;
	uint8_t pad_answer;
	/* Corrupt the CRC of the next block that carries answers */
	bool corrupt_next;
	/* Leave the next request without an answer */
	bool drop_next;
	/* Bytes of each stream received, and whether its data was in order */
	uint16_t stream_rx[TI_CC14XX_MAX_STREAMS];
	bool stream_bad[TI_CC14XX_MAX_STREAMS];
	bool stream_flushed[TI_CC14XX_MAX_STREAMS];
};

static void trx_emul_set_int(const struct emul *target, bool asserted)
{
	const struct trx_emul_cfg *cfg = target->cfg;

	/* Active low: asserted drives the line to 0 */
	(void)gpio_emul_input_set(cfg->int_gpio.port, cfg->int_gpio.pin, asserted ? 0 : 1);
}

static void trx_emul_add(struct trx_emul_data *data, const void *rec, size_t len)
{
	size_t padded = ROUND_UP(len, 4U);

	if ((data->out_len + padded) > sizeof(data->out)) {
		data->stats.dropped++;
		return;
	}
	memcpy(&data->out[data->out_len], rec, len);
	memset(&data->out[data->out_len + len], 0, padded - len);
	data->out_len += padded;
}

static void trx_emul_answer(struct trx_emul_data *data, const struct ti_cc14xx_req *req,
			    uint8_t tid)
{
	uint8_t buf[sizeof(struct ti_cc14xx_req_last_status) + 1U] = {0};
	struct ti_cc14xx_req_last_status *ls = (struct ti_cc14xx_req_last_status *)buf;
	uint8_t type = req->header.request;

	data->stats.requests[type & 0x7FU]++;
	if (data->drop_next) {
		data->drop_next = false;
		return;
	}

	ls->header.request = TI_CC14XX_REQ_LAST_STATUS;
	ls->header.len = sizeof(*ls);
	ls->req = type;
	ls->tid = tid;
	ls->status = data->status[type & 0x7FU];

	if (type == TI_CC14XX_REQ_CONFIG_LIST) {
		/* No configuration stored: count 0, then an empty list */
		struct ti_cc14xx_req_config_list_rsp rsp = {
			.header.len = sizeof(rsp),
			.header.request = TI_CC14XX_REQ_CONFIG_LIST_RSP,
		};

		ls->header.len = sizeof(*ls) + 1U;
		ls->params[0] = 0U;
		trx_emul_add(data, ls, ls->header.len);
		if (ls->status == TI_CC14XX_STATUS_SUCCESS) {
			trx_emul_add(data, &rsp, sizeof(rsp));
		}
		return;
	}

	trx_emul_add(data, ls, ls->header.len);

	if (type == TI_CC14XX_REQ_STREAM_STORE) {
		const struct ti_cc14xx_req_stream_store *ss = (const void *)req;
		uint16_t n = req->header.len - sizeof(*ss);
		uint8_t id = ss->stream_id;

		if (id < TI_CC14XX_MAX_STREAMS) {
			if (ss->start) {
				data->stream_rx[id] = 0U;
				data->stream_bad[id] = false;
				data->stream_flushed[id] = false;
			}
			/* Test payloads hold the byte offset, modulo 256 */
			for (uint16_t i = 0U; i < n; i++) {
				if (ss->data[i] != (uint8_t)(data->stream_rx[id] + i)) {
					data->stream_bad[id] = true;
				}
			}
			data->stream_rx[id] += n;
			if (ss->md == 0U) {
				data->stats.streams_done++;
				if (data->stream_bad[id]) {
					data->stats.stream_errors++;
				}
			}
			/* A streamed store asks for the rest after its first fragment */
			if ((ss->retention == TI_CC14XX_RETENTION_FLUSH_STREAMING) && ss->md &&
			    !data->stream_flushed[id]) {
				const struct ti_cc14xx_req_stream_flush sf = {
					.header.len = sizeof(sf),
					.header.request = TI_CC14XX_REQ_STREAM_FLUSH,
					.stream_id = id,
				};

				data->stream_flushed[id] = true;
				trx_emul_add(data, &sf, sizeof(sf));
			}
		}
	}

	/* Filler records make the next block longer than the first read */
	for (uint8_t i = 0U; i < data->pad_answer; i++) {
		const struct ti_cc14xx_req_ping ping = {
			.header.len = sizeof(ping),
			.header.request = TI_CC14XX_REQ_PING,
			.ping_data = i,
		};

		trx_emul_add(data, &ping, sizeof(ping));
	}
}

static void trx_emul_rx_block(struct trx_emul_data *data, const uint8_t *blk, size_t got)
{
	const union ti_cc14xx_transaction_header *hdr = (const void *)blk;
	uint8_t len = hdr->host.len;
	uint16_t crc;

	if (len == 0U) {
		/* A read only transaction */
		return;
	}
	if ((len > MAX_TLEN) || (got < (HDR_LEN + len + CRC_LEN))) {
		data->stats.bad_blocks++;
		return;
	}
	crc = crc16_itu_t(0xFFFFU, blk, HDR_LEN + len);
	if (crc != sys_get_be16(&blk[HDR_LEN + len])) {
		data->stats.bad_crc++;
		return;
	}
	if (hdr->host.tid_tx != data->expect_tid) {
		data->stats.bad_tid++;
	}
	data->expect_tid = (hdr->host.tid_tx == 15U) ? 1U : (hdr->host.tid_tx + 1U);
	data->stats.blocks++;

	for (size_t i = 0U; i < len;) {
		const struct ti_cc14xx_req *req = (const void *)&blk[HDR_LEN + i];

		if ((req->header.len < sizeof(req->header)) || ((i + req->header.len) > len)) {
			data->stats.bad_blocks++;
			return;
		}
		trx_emul_answer(data, req, hdr->host.tid_tx);
		i += ROUND_UP(req->header.len, 4U);
	}
}

/* Build the next block for the host from the pending answer records */
static void trx_emul_build_block(struct trx_emul_data *data)
{
	union ti_cc14xx_transaction_header *hdr = (void *)data->blk;
	size_t len = 0U;
	uint16_t crc;

	memset(data->blk, 0, sizeof(data->blk));

	/* Whole records only, as many as fit */
	while (len < data->out_len) {
		size_t rec = ROUND_UP(data->out[len], 4U);

		if ((rec == 0U) || ((len + rec) > MAX_TLEN)) {
			break;
		}
		len += rec;
	}

	hdr->trx.free = 15U;
	hdr->trx.len = len;
	hdr->trx.data_rdy_n = (len == 0U) ? 1U : 0U;
	if (len > 0U) {
		hdr->trx.tid_tx = data->tid_tx;
		data->tid_tx = (data->tid_tx == 15U) ? 1U : (data->tid_tx + 1U);
		memcpy(&data->blk[HDR_LEN], data->out, len);
		memmove(data->out, &data->out[len], data->out_len - len);
		data->out_len -= len;
	}
	crc = crc16_itu_t(0xFFFFU, data->blk, HDR_LEN + len);
	if ((len > 0U) && data->corrupt_next) {
		data->corrupt_next = false;
		crc ^= 0x5A5AU;
	}
	sys_put_be16(crc, &data->blk[HDR_LEN + len]);
	data->blk_len = HDR_LEN + len + CRC_LEN;
	data->blk_pos = 0U;
}

static int trx_emul_io(const struct emul *target, const struct spi_config *config,
		       const struct spi_buf_set *tx_bufs, const struct spi_buf_set *rx_bufs)
{
	struct trx_emul_data *data = target->data;
	uint8_t tx[TI_CC14XX_SPI_BLOCK_SIZE] = {0};
	size_t tx_len = 0U;
	size_t rx_len = 0U;
	size_t pos = 0U;
	bool second;
	k_spinlock_key_t key;

	ARG_UNUSED(config);

	if (tx_bufs != NULL) {
		for (size_t i = 0U; i < tx_bufs->count; i++) {
			const struct spi_buf *b = &tx_bufs->buffers[i];

			if ((tx_len + b->len) > sizeof(tx)) {
				return -EINVAL;
			}
			if (b->buf != NULL) {
				memcpy(&tx[tx_len], b->buf, b->len);
			}
			tx_len += b->len;
		}
	}
	if (rx_bufs != NULL) {
		for (size_t i = 0U; i < rx_bufs->count; i++) {
			rx_len += rx_bufs->buffers[i].len;
		}
	}

	key = k_spin_lock(&data->lock);

	/* The second read of a transaction continues the block being clocked out */
	second = (data->blk_pos > 0U) && (data->blk_pos < data->blk_len);
	if (!second) {
		trx_emul_rx_block(data, tx, tx_len);
		trx_emul_build_block(data);
		data->stats.transactions++;
	} else {
		data->stats.second_reads++;
	}

	if (rx_bufs != NULL) {
		for (size_t i = 0U; i < rx_bufs->count; i++) {
			const struct spi_buf *b = &rx_bufs->buffers[i];

			for (size_t j = 0U; j < b->len; j++, pos++) {
				size_t at = data->blk_pos + pos;
				uint8_t v = (at < data->blk_len) ? data->blk[at] : 0U;

				if (b->buf != NULL) {
					((uint8_t *)b->buf)[j] = v;
				}
			}
		}
	}
	data->blk_pos += rx_len;
	if (data->blk_pos >= data->blk_len) {
		data->blk_pos = 0U;
		data->blk_len = 0U;
	}

	k_spin_unlock(&data->lock, key);

	/* INT shows that answers wait; the edge makes the host read them */
	trx_emul_set_int(target, false);
	if (data->out_len > 0U) {
		trx_emul_set_int(target, true);
	}

	return 0;
}

void trx_emul_reset(const struct emul *target)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	memset(&data->stats, 0, sizeof(data->stats));
	memset(data->status, 0, sizeof(data->status));
	data->out_len = 0U;
	data->blk_len = 0U;
	data->blk_pos = 0U;
	data->expect_tid = 1U;
	data->tid_tx = 1U;
	data->pad_answer = 0U;
	data->corrupt_next = false;
	data->drop_next = false;
	k_spin_unlock(&data->lock, key);

	trx_emul_set_int(target, false);
}

void trx_emul_set_status(const struct emul *target, uint8_t request, uint8_t status)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->status[request & 0x7FU] = status;
	k_spin_unlock(&data->lock, key);
}

void trx_emul_set_padding(const struct emul *target, uint8_t records)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->pad_answer = records;
	k_spin_unlock(&data->lock, key);
}

void trx_emul_corrupt_next(const struct emul *target)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->corrupt_next = true;
	k_spin_unlock(&data->lock, key);
}

void trx_emul_drop_next_answer(const struct emul *target)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->drop_next = true;
	k_spin_unlock(&data->lock, key);
}

void trx_emul_get_stats(const struct emul *target, struct trx_emul_stats *stats)
{
	struct trx_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	*stats = data->stats;
	k_spin_unlock(&data->lock, key);
}

static int trx_emul_init(const struct emul *target, const struct device *parent)
{
	ARG_UNUSED(parent);

	/* The driver configures INT later; until then the line is not an input */
	trx_emul_reset(target);

	return 0;
}

static const struct spi_emul_api trx_emul_api = {
	.io = trx_emul_io,
};

#define TRX_EMUL_DEFINE(node)                                                                      \
	static struct trx_emul_data trx_emul_data_##node;                                          \
	static const struct trx_emul_cfg trx_emul_cfg_##node = {                                   \
		.int_gpio = GPIO_DT_SPEC_GET(DT_NODELABEL(node), trx_host_spi_int_gpios),          \
	};                                                                                         \
	EMUL_DT_DEFINE(DT_NODELABEL(node), trx_emul_init, &trx_emul_data_##node,                   \
		       &trx_emul_cfg_##node, &trx_emul_api, NULL)

TRX_EMUL_DEFINE(trx0);
TRX_EMUL_DEFINE(trx1);
