/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 *
 * Hardware independent TRX SPI master protocol core. See trx_spi_core.h.
 * The request payload is zero padded to a 4-byte multiple and the CRC covers the padding.
 */
#include "trx_spi_core.h"
#include <string.h>

#define TRX_SEND_COMMAND_MAX_ATTEMPTS 6
#define TRX_ALIGN4(x)                 ((uint8_t)(((x) + 3U) & ~3U))

static uint16_t crc_table[256];
static bool crc_table_ready;

static void crc_init_table(void)
{
	uint16_t i;
	int b;

	for (i = 0; i < 256; i++) {
		uint16_t crc = (uint16_t)(i << 8);

		for (b = 0; b < 8; b++) {
			crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U)
					      : (uint16_t)(crc << 1);
		}
		crc_table[i] = crc;
	}
	crc_table_ready = true;
}

uint16_t trx_spi_crc16(const uint8_t *data, uint16_t len)
{
	uint16_t crc = 0xFFFFU;
	uint16_t i;

	if (!crc_table_ready) {
		crc_init_table();
	}
	for (i = 0; i < len; i++) {
		crc = (uint16_t)((crc << 8) ^ crc_table[(crc >> 8) ^ data[i]]);
	}
	return crc;
}

struct resp_info {
	uint8_t free_blocks;
	bool error;
	bool data_ready;
	bool chip_ready;
	uint8_t payload_len;
	uint8_t tid_tx;
	uint8_t tid_ack;
	uint8_t status;
};

/* Validates length and CRC of a received block; rx holds at least rx_len bytes */
static bool parse_response(const uint8_t *rx, uint16_t rx_len, struct resp_info *info)
{
	uint16_t real_len;
	uint16_t crc_calc;
	uint16_t crc_wire;

	if (rx_len < (TRX_HEADER_SIZE + TRX_CRC_SIZE)) {
		TRXLOG(TRXLOG_ERROR, "rx block too short: %u bytes (need >= %d)",
		       (unsigned int)rx_len, TRX_HEADER_SIZE + TRX_CRC_SIZE);
		return false;
	}
	if (rx[1] > TRX_MAX_PAYLOAD_SIZE) {
		TRXLOG(TRXLOG_ERROR,
		       "rx header declares payload length %u > max %d (bus noise, or TRX not "
		       "driving MISO)",
		       (unsigned int)rx[1], TRX_MAX_PAYLOAD_SIZE);
		trx_spi_log_hex(TRXLOG_ERROR, "bad rx block", rx, rx_len);
		return false;
	}
	real_len = (uint16_t)(TRX_HEADER_SIZE + rx[1] + TRX_CRC_SIZE);
	if (real_len > rx_len) {
		TRXLOG(TRXLOG_ERROR, "rx block truncated: header says %u bytes, only %u clocked",
		       (unsigned int)real_len, (unsigned int)rx_len);
		trx_spi_log_hex(TRXLOG_ERROR, "truncated rx block", rx, rx_len);
		return false;
	}
	crc_calc = trx_spi_crc16(rx, (uint16_t)(real_len - TRX_CRC_SIZE));
	crc_wire = (uint16_t)(((uint16_t)rx[real_len - 2] << 8) | rx[real_len - 1]);
	if (crc_calc != crc_wire) {
		TRXLOG(TRXLOG_ERROR,
		       "rx CRC error: calc 0x%04X, wire 0x%04X (len %u). Check wiring, clock "
		       "speed, chip ready",
		       (unsigned int)crc_calc, (unsigned int)crc_wire, (unsigned int)real_len);
		trx_spi_log_hex(TRXLOG_ERROR, "rx block with bad CRC", rx, real_len);
		return false;
	}
	info->free_blocks = rx[0] & TRX_HDR0_FREE_MASK;
	info->error = (rx[0] & TRX_HDR0_ERROR_MASK) != 0;
	info->data_ready = (rx[0] & TRX_HDR0_DRDY_N_MASK) == 0;
	info->chip_ready = (rx[0] & TRX_HDR0_CRDY_N_MASK) == 0;
	info->payload_len = rx[1];
	info->tid_tx = rx[2] & 0x0F;
	info->tid_ack = (uint8_t)((rx[2] & 0xF0) >> 4);
	info->status = rx[3];
	TRXLOG(TRXLOG_DEBUG,
	       "rx hdr: free=%u error=%d data_rdy=%d chip_rdy=%d len=%u tid_tx=%u tid_ack=%u "
	       "status=0x%02X",
	       (unsigned int)info->free_blocks, info->error, info->data_ready, info->chip_ready,
	       (unsigned int)info->payload_len, (unsigned int)info->tid_tx,
	       (unsigned int)info->tid_ack, (unsigned int)info->status);
	return true;
}

void trx_spi_core_reset_state(struct trx_spi_core *c)
{
	TRXLOG(TRXLOG_INFO, "core: host state reset (tid_tx=1, tid_ack=0)");
	c->host_tid_tx = 1;
	c->trx_tid_rx = 0;
	c->free_blocks = 0x0F;
	c->trx_error = false;
}

void trx_spi_core_init(struct trx_spi_core *c, const struct trx_spi_ops *ops, void *ctx,
		       trx_spi_block_cb cb, void *user)
{
	memset(c, 0, sizeof(*c));
	c->ops = *ops;
	c->ctx = ctx;
	c->block_cb = cb;
	c->block_user = user;
	trx_spi_core_reset_state(c);
}

/* One CS cycle clocking max(tx_len, min_rx_len) bytes */
static int do_transfer(struct trx_spi_core *c, const uint8_t *tx, uint16_t tx_len,
		       uint16_t min_rx_len, uint8_t *rx, uint16_t *rx_len)
{
	uint8_t tx_buf[TRX_SPIBLOCK_SIZE];
	uint8_t rx_buf[TRX_SPIBLOCK_SIZE];
	uint16_t len = (tx_len > min_rx_len) ? tx_len : min_rx_len;
	uint64_t t0;
	uint64_t dt;
	int ret;

	if (len > TRX_SPIBLOCK_SIZE) {
		TRXLOG(TRXLOG_ERROR, "transfer length %u exceeds block size %d", (unsigned int)len,
		       TRX_SPIBLOCK_SIZE);
		return TRXSPI_ERR_IO;
	}
	memset(tx_buf, 0, sizeof(tx_buf));
	memset(rx_buf, 0, sizeof(rx_buf));
	if (tx != NULL && tx_len > 0) {
		memcpy(tx_buf, tx, tx_len);
	}
	if (tx_len > 0) {
		trx_spi_log_hex(TRXLOG_TRACE, "SPI MOSI", tx_buf, len);
	}
	t0 = trx_spi_now_us();
	ret = c->ops.transfer(c->ctx, tx_buf, rx_buf, len);
	dt = trx_spi_now_us() - t0;
	c->xfers++;
	c->xfer_bytes += len;
	c->xfer_us_total += dt;
	if (dt > c->xfer_us_max) {
		c->xfer_us_max = dt;
	}
	if (dt > TRX_SLOW_XFER_US) {
		c->slow_xfers++;
		TRXLOG(TRXLOG_WARN,
		       "slow SPI transfer: %llu us for %u bytes (limit %d us): USB/scheduling "
		       "latency?",
		       (unsigned long long)dt, (unsigned int)len, TRX_SLOW_XFER_US);
	}
	/* The TRX recovers its RX CRC engine after every CS deassert */
	c->ops.delay_us(c->ctx, TRX_CS_REASSERT_GUARD_US);
	if (ret < 0) {
		c->io_errors++;
		TRXLOG(TRXLOG_ERROR,
		       "SPI transfer of %u bytes failed (bus/USB error) after %llu us",
		       (unsigned int)len, (unsigned long long)dt);
		return TRXSPI_ERR_IO;
	}
	TRXLOG(TRXLOG_DEBUG, "SPI xfer %u bytes (tx %u) in %llu us", (unsigned int)len,
	       (unsigned int)tx_len, (unsigned long long)dt);
	trx_spi_log_hex(TRXLOG_TRACE, "SPI MISO", rx_buf, len);
	memcpy(rx, rx_buf, len);
	*rx_len = len;
	return TRXSPI_OK;
}

/* Reads the remainder of a block whose probe showed a longer payload */
static int extend_read(struct trx_spi_core *c, uint8_t *rx, uint16_t *rx_len)
{
	uint16_t full;

	if (*rx_len < TRX_HEADER_SIZE) {
		return TRXSPI_ERR_IO;
	}
	if (rx[1] > TRX_MAX_PAYLOAD_SIZE) {
		c->crc_errors++;
		TRXLOG(TRXLOG_ERROR,
		       "probe read: payload length %u > max %d (header %02X %02X %02X %02X): bus "
		       "noise or TRX idle",
		       (unsigned int)rx[1], TRX_MAX_PAYLOAD_SIZE, rx[0], rx[1], rx[2], rx[3]);
		return TRXSPI_ERR_CRC;
	}
	full = (uint16_t)(TRX_HEADER_SIZE + rx[1] + TRX_CRC_SIZE);
	if (full > *rx_len) {
		/* Reopen CS and clock the whole block again (as the tested master does) */
		TRXLOG(TRXLOG_DEBUG,
		       "probe read shows payload %u: re-reading full block of %u bytes",
		       (unsigned int)rx[1], (unsigned int)full);
		memcpy(c->last_probe, rx, sizeof(c->last_probe));
		return do_transfer(c, NULL, 0, full, rx, rx_len);
	}
	return TRXSPI_OK;
}

/* Reads one response block: in one CS cycle of the block's own length where the
 * backend can do that, otherwise as a whole 128-byte block.
 */
static int read_response(struct trx_spi_core *c, uint8_t *rx, uint16_t *rx_len)
{
	uint16_t got = 0;
	uint64_t t0;
	uint64_t dt;
	int ret;

	if (c->ops.read_block == NULL) {
		ret = do_transfer(c, NULL, 0, TRX_READ_PROBE_LEN, rx, rx_len);
		if (ret < 0) {
			return ret;
		}
		return extend_read(c, rx, rx_len);
	}
	memset(rx, 0, TRX_SPIBLOCK_SIZE);
	t0 = trx_spi_now_us();
	ret = c->ops.read_block(c->ctx, rx, TRX_READ_HEAD_LEN, TRX_SPIBLOCK_SIZE, &got);
	dt = trx_spi_now_us() - t0;
	c->xfers++;
	c->xfer_bytes += got;
	c->xfer_us_total += dt;
	if (dt > c->xfer_us_max) {
		c->xfer_us_max = dt;
	}
	/* The TRX recovers its RX CRC engine after every CS deassert */
	c->ops.delay_us(c->ctx, TRX_CS_REASSERT_GUARD_US);
	if (ret < 0) {
		c->io_errors++;
		TRXLOG(TRXLOG_ERROR, "SPI block read failed (bus error) after %llu us",
		       (unsigned long long)dt);
		return TRXSPI_ERR_IO;
	}
	memcpy(c->last_probe, rx, sizeof(c->last_probe));
	trx_spi_log_hex(TRXLOG_TRACE, "SPI MISO", rx, got);
	*rx_len = got;
	return TRXSPI_OK;
}

static void note_response(struct trx_spi_core *c, const struct resp_info *info)
{
	if (info->free_blocks < TRX_MIN_FREE_BLOCKS && c->free_blocks >= TRX_MIN_FREE_BLOCKS) {
		c->low_free_blocks++;
		TRXLOG(TRXLOG_WARN,
		       "TRX reports only %u free SPI blocks (need >= %d): it is falling behind",
		       (unsigned int)info->free_blocks, TRX_MIN_FREE_BLOCKS);
	}
	c->free_blocks = info->free_blocks;
	c->trx_error = info->error;
	if (info->tid_tx != 0) {
		c->trx_tid_rx = info->tid_tx;
	}
}

/* Outcome of one request block (see exchange()) */
#define XCHG_OK        0 /* LastStatus for this TID is in rx */
#define XCHG_REJECTED  1 /* the TRX saw a CRC error: the block was dropped, not executed */
#define XCHG_UNCERTAIN 2 /* no verdict: the TRX may or may not have executed the request */

static uint8_t tid_next(uint8_t tid)
{
	return (tid >= TRX_TID_MAX) ? 1 : (uint8_t)(tid + 1);
}

/* A TRX_Request_TransportError payload: [len][request=2][tid_ok:4 | tid_error:4 << 4][error].
 * Returns the error code, or -1 when the payload is something else.
 *
 * TID_UNEXPECTED is special: the TRX has already executed the request that carried the
 * wrong TID (Transport.c runs the request, then update_tid_ack() complains) and it keeps
 * expecting tid_ok. So the host adopts tid_ok for its next request and must NOT send the
 * request again.
 */
static int note_error_block(struct trx_spi_core *c, const uint8_t *e, uint8_t len)
{
	c->trx_errors++;
	if (len < 4 || e[1] != TRX_REQ_TRANSPORT_ERROR) {
		TRXLOG(TRXLOG_WARN, "TRX error block of %u bytes, request type %u",
		       (unsigned int)len, (len >= 2) ? (unsigned int)e[1] : 0U);
		return -1;
	}
	if (e[3] == TRX_TRANSPORT_ERROR_TID_UNEXPECTED && (e[2] & 0x0FU) != 0U) {
		c->tid_resyncs++;
		c->tid_expected = (uint8_t)(e[2] & 0x0FU);
		c->tid_rejected = (uint8_t)(e[2] >> 4);
		c->host_tid_tx = c->tid_expected;
		TRXLOG(TRXLOG_WARN,
		       "TID_UNEXPECTED: TRX got tid %u but expects %u; adopting %u (normal once "
		       "after a host restart)",
		       (unsigned int)c->tid_rejected, (unsigned int)c->tid_expected,
		       (unsigned int)c->tid_expected);
	} else {
		TRXLOG(TRXLOG_WARN, "TRX transport error %u (0=CRC 1=RX alloc 2=TX alloc 3=TID)",
		       (unsigned int)e[3]);
	}
	return (int)e[3];
}

/* Sends one request block with the given TID and reads blocks until its LastStatus, for
 * at most wait_ms. Received-frame blocks that are queued ahead of the status go to the
 * block callback. With payload == NULL nothing is sent: the host only listens for the
 * LastStatus of request type `req` and TID `tid_tx`.
 * A LastStatus with this TID but another request type belongs to the request that
 * settle() is asking about (the probe reuses its TID): it is kept in c->late_status.
 * On XCHG_OK *status points at the LastStatus request inside rx.
 * Returns XCHG_* or a negative TRXSPI_ERR_* for a bus failure.
 */
static int exchange(struct trx_spi_core *c, const uint8_t *payload, uint8_t len, uint8_t req,
		    uint8_t tid_tx, uint32_t wait_ms, uint8_t *rx, struct resp_info *info,
		    const uint8_t **status)
{
	uint64_t t0 = trx_spi_now_us();
	int status_off;
	uint8_t tx[TRX_SPIBLOCK_SIZE];
	uint16_t rx_actual = 0;
	uint8_t padded = TRX_ALIGN4(len);
	uint16_t total;
	uint16_t crc;
	bool have_undrained;
	int drain;
	int ret;

	if (payload == NULL) {
		have_undrained = false;
		goto listen;
	}
	if (padded > TRX_MAX_PAYLOAD_SIZE) {
		padded = len;
	}
	memset(tx, 0, sizeof(tx));
	tx[1] = padded;
	tx[2] = (uint8_t)((tid_tx & 0x0F) | ((c->trx_tid_rx & 0x0F) << 4));
	if (len > 0) {
		memcpy(&tx[TRX_HEADER_SIZE], payload, len);
	}
	crc = trx_spi_crc16(tx, (uint16_t)(TRX_HEADER_SIZE + padded));
	tx[TRX_HEADER_SIZE + padded] = (uint8_t)(crc >> 8);
	tx[TRX_HEADER_SIZE + padded + 1] = (uint8_t)(crc & 0xFF);
	total = (uint16_t)(TRX_HEADER_SIZE + padded + TRX_CRC_SIZE);
	c->last_tid_sent = tid_tx;

	TRXLOG(TRXLOG_DEBUG, "tx request #%u: %u bytes (padded %u), tid_tx=%u tid_ack=%u, type %u",
	       (unsigned int)c->requests, (unsigned int)len, (unsigned int)padded,
	       (unsigned int)tid_tx, (unsigned int)c->trx_tid_rx,
	       (len >= 2) ? (unsigned int)payload[1] : 0U);
	trx_spi_log_hex(TRXLOG_TRACE, "tx block", tx, total);

	/* Full duplex: this transfer's MISO half may already carry an earlier
	 * response block, which must go through the same handling as any other.
	 */
	ret = do_transfer(c, tx, total, TRX_READ_PROBE_LEN, rx, &rx_actual);
	if (ret < 0) {
		return ret;
	}
	have_undrained = (rx_actual >= TRX_HEADER_SIZE) && ((rx[0] & TRX_HDR0_DRDY_N_MASK) == 0);
	if (have_undrained) {
		ret = extend_read(c, rx, &rx_actual);
		if (ret == TRXSPI_ERR_CRC) {
			return XCHG_UNCERTAIN;
		}
		if (ret < 0) {
			return ret;
		}
	}

listen:
	for (drain = 0; drain < TRX_RESPONSE_DRAIN_MAX; drain++) {
		if (have_undrained) {
			have_undrained = false;
		} else {
			uint64_t waited_ms = (trx_spi_now_us() - t0) / 1000U;

			if (waited_ms >= wait_ms) {
				break;
			}
			if (!c->ops.int_asserted(c->ctx)) {
				uint64_t w0 = trx_spi_now_us();
				int wr = c->ops.wait_int(c->ctx, (uint32_t)(wait_ms - waited_ms));

				if (payload != NULL) {
					uint32_t w = (uint32_t)(trx_spi_now_us() - w0);
					uint32_t lim = 200U;
					int bi = 0;

					c->prof_int_wait_us += w;
					while (bi < 6 && w >= lim) {
						lim *= 2U;
						bi++;
					}
					c->prof_wait_hist[bi]++;
				}
				if (wr < 0) {
					break;
				}
			}
			ret = read_response(c, rx, &rx_actual);
			if (ret == TRXSPI_ERR_CRC) {
				return XCHG_UNCERTAIN;
			}
			if (ret < 0) {
				return ret;
			}
		}
		if (!parse_response(rx, rx_actual, info)) {
			c->crc_errors++;
			TRXLOG(TRXLOG_ERROR,
			       "request #%u: response failed validation (crc_errors=%u, last "
			       "probe %02X %02X %02X %02X)",
			       (unsigned int)c->requests, (unsigned int)c->crc_errors,
			       c->last_probe[0], c->last_probe[1], c->last_probe[2],
			       c->last_probe[3]);
			return XCHG_UNCERTAIN;
		}
		note_response(c, info);
		if (info->error) {
			if (note_error_block(c, &rx[TRX_HEADER_SIZE], info->payload_len) ==
				    TRX_TRANSPORT_ERROR_CRC &&
			    (rx[TRX_HEADER_SIZE + 2] >> 4) == tid_tx) {
				return XCHG_REJECTED;
			}
			/* TID or allocation error: the request itself was queued and executed,
			 * its LastStatus follows. A CRC error with another TID is a late one
			 * for an earlier request, or the TID itself was damaged: then no
			 * LastStatus comes and settle() finds out.
			 */
			continue;
		}
		/* A block is a list of 4-byte aligned requests: the LastStatus is normally
		 * alone, but nothing stops the TRX from packing it with stream data.
		 */
		{
			const uint8_t *p = &rx[TRX_HEADER_SIZE];
			uint16_t off = 0;
			bool other = false;

			status_off = -1;
			while (off + 2U <= info->payload_len && p[off] >= 2U &&
			       off + p[off] <= info->payload_len) {
				if (p[off + 1U] != TRX_REQ_LAST_STATUS) {
					other = true;
				} else if (p[off] >= 4U &&
					   (p[off + 3U] & 0x0FU) == (tid_tx & 0x0FU)) {
					if ((p[off + 2U] & 0x7FU) == (req & 0x7FU)) {
						status_off = (int)off;
					} else {
						memcpy(c->late_status, &p[off], 4U);
						c->late_valid = true;
					}
				} else {
					c->stale_status++;
					TRXLOG(TRXLOG_WARN,
					       "stale LastStatus (tid %u, waiting for %u) dropped",
					       (unsigned int)(p[off + 3U] & 0x0FU),
					       (unsigned int)tid_tx);
				}
				off = (uint16_t)((off + p[off] + 3U) & ~3U);
			}
			if (other) {
				/* Side effect requests (stream data, flow report ...) */
				c->unexpected_blocks++;
				if (c->block_cb != NULL) {
					c->block_cb(c->block_user, p, info->payload_len);
				}
			}
			if (status_off >= 0) {
				uint64_t dt = trx_spi_now_us() - t0;

				if (payload != NULL) {
					c->prof_xchg_us += dt;
					c->prof_xchg_n++;
				}
				if (payload != NULL && dt > c->status_wait_us_max) {
					c->status_wait_us_max = (uint32_t)dt;
				}
				*status = &p[status_off];
				return XCHG_OK;
			}
		}
	}
	c->timeouts++;
	TRXLOG(TRXLOG_WARN,
	       "no LastStatus (type %u, tid %u) for request #%u within %u ms / %d blocks "
	       "(last tid_rx=%u free=%u)",
	       (unsigned int)req, (unsigned int)tid_tx, (unsigned int)c->requests,
	       (unsigned int)wait_ms, drain, (unsigned int)c->trx_tid_rx,
	       (unsigned int)c->free_blocks);
	return XCHG_UNCERTAIN;
}

/* After an exchange without a verdict: did the TRX execute the request that went out with
 * `tid`? A harmless request (UTIL_TIME) is sent with the same TID. If the TRX takes it
 * silently, the first one never arrived (returns 0). If the TRX answers TID_UNEXPECTED and
 * expects tid+1, the first one was executed (returns 1). Negative: could not find out, also
 * when an earlier probe got no answer: that probe may be what used up the TID.
 */
static int settle(struct trx_spi_core *c, uint8_t tid)
{
	static const uint8_t probe[2] = {2U, TRX_REQ_UTIL_TIME};
	uint8_t rx[TRX_SPIBLOCK_SIZE];
	struct resp_info info;
	const uint8_t *st;
	bool probe_lost = false;
	int i;

	for (i = 0; i < TRX_SEND_COMMAND_MAX_ATTEMPTS; i++) {
		int r;

		c->ops.delay_us(c->ctx, 1000U * (uint32_t)(i + 1));
		c->tid_expected = 0;
		c->host_tid_tx = tid_next(tid);
		r = exchange(c, probe, sizeof(probe), TRX_REQ_UTIL_TIME, tid, TRX_INT_TIMEOUT_MS,
			     rx, &info, &st);
		if (r < 0) {
			return r;
		}
		if (r != XCHG_OK) {
			probe_lost = true;
			continue;
		}
		if (c->tid_expected == 0) {
			return 0; /* probe took the TID: the request had not arrived */
		}
		if (c->tid_expected == tid_next(tid)) {
			/* A late LastStatus of the request itself is proof in any case */
			return (probe_lost && !c->late_valid) ? TRXSPI_ERR_TIMEOUT : 1;
		}
		/* TIDs were out of step for another reason; host_tid_tx is adopted, and the
		 * request is treated as not delivered
		 */
		return 0;
	}
	return TRXSPI_ERR_TIMEOUT;
}

int trx_spi_core_send_command(struct trx_spi_core *c, const uint8_t *payload, uint8_t len,
			      uint8_t *out, uint16_t *out_len)
{
	int attempt;

	if (len > TRX_MAX_PAYLOAD_SIZE) {
		TRXLOG(TRXLOG_ERROR, "command of %u bytes exceeds max payload %d",
		       (unsigned int)len, TRX_MAX_PAYLOAD_SIZE);
		return TRXSPI_ERR_IO;
	}
	c->requests++;

	for (attempt = 0; attempt < TRX_SEND_COMMAND_MAX_ATTEMPTS; attempt++) {
		uint8_t rx[TRX_SPIBLOCK_SIZE];
		struct resp_info info;
		const uint8_t *st = NULL;
		uint8_t tid_tx = c->host_tid_tx;
		uint8_t req = (uint8_t)((len >= 2) ? (payload[1] & 0x7FU) : 0U);
		int r;

		if (tid_tx == 0 || tid_tx > TRX_TID_MAX) {
			tid_tx = 1;
		}
		c->host_tid_tx = tid_next(tid_tx);
		r = exchange(c, payload, len, req, tid_tx, TRX_STATUS_WAIT_MS, rx, &info, &st);
		if (r < 0) {
			return r;
		}
		if (r == XCHG_OK) {
			if (out != NULL && out_len != NULL) {
				memcpy(out, st, st[0]);
				*out_len = st[0];
			}
			return TRXSPI_OK;
		}
		c->transport_retries++;
		if (r == XCHG_REJECTED) {
			/* Dropped by the TRX before execution: same TID again */
			TRXLOG(TRXLOG_WARN,
			       "request #%u hit a CRC error at the TRX (attempt %d): sending it "
			       "again",
			       (unsigned int)c->requests, attempt + 1);
			c->host_tid_tx = tid_tx;
			c->ops.delay_us(c->ctx, 1000U * (uint32_t)(attempt + 1));
			continue;
		}
		c->late_valid = false;
		r = settle(c, tid_tx);
		if (r < 0) {
			TRXLOG(TRXLOG_ERROR, "request #%u: no verdict and the TRX does not answer",
			       (unsigned int)c->requests);
			return r;
		}
		if (r == 1) {
			/* Executed. Its LastStatus is either late (already seen while
			 * settling, or still to come) or was lost on the bus.
			 */
			uint8_t late[4];

			if (!c->late_valid && exchange(c, NULL, 0, req, tid_tx, TRX_INT_TIMEOUT_MS,
						       rx, &info, &st) == XCHG_OK) {
				memcpy(c->late_status, st, 4U);
				c->late_valid = true;
			}
			if (c->late_valid) {
				c->late_status_n++;
				memcpy(late, c->late_status, 4U);
				TRXLOG(TRXLOG_WARN,
				       "request #%u was executed, its LastStatus came late",
				       (unsigned int)c->requests);
			} else {
				c->lost_status++;
				late[0] = 4U;
				late[1] = TRX_REQ_LAST_STATUS;
				late[2] = req;
				late[3] = (uint8_t)(tid_tx & 0x0FU);
				TRXLOG(TRXLOG_WARN,
				       "request #%u was executed, its LastStatus was lost",
				       (unsigned int)c->requests);
			}
			c->late_valid = false;
			if (out != NULL && out_len != NULL) {
				memcpy(out, late, 4U);
				*out_len = 4U;
			}
			c->last_tid_sent = tid_tx;
			return TRXSPI_OK;
		}
		TRXLOG(TRXLOG_WARN,
		       "request #%u did not reach the TRX (attempt %d): sending it again",
		       (unsigned int)c->requests, attempt + 1);
	}
	TRXLOG(TRXLOG_ERROR, "request #%u failed after %d attempts", (unsigned int)c->requests,
	       TRX_SEND_COMMAND_MAX_ATTEMPTS);
	return TRXSPI_ERR_DEVICE;
}

void trx_spi_core_log_stats(const struct trx_spi_core *c, int level)
{
	/* Two lines: one log line holds about 150 characters */
	TRXLOG(level,
	       "core stats: requests=%u xfers=%llu bytes=%llu avg=%llu us max=%llu us slow=%u "
	       "status_wait_max=%u us",
	       (unsigned int)c->requests, (unsigned long long)c->xfers,
	       (unsigned long long)c->xfer_bytes,
	       (unsigned long long)(c->xfers ? c->xfer_us_total / c->xfers : 0ULL),
	       (unsigned long long)c->xfer_us_max, (unsigned int)c->slow_xfers,
	       (unsigned int)c->status_wait_us_max);
	TRXLOG(level, "core prof: xchg_n=%u xchg_us=%llu int_wait_us=%llu xfer_us=%llu",
	       (unsigned int)c->prof_xchg_n, (unsigned long long)c->prof_xchg_us,
	       (unsigned long long)c->prof_int_wait_us, (unsigned long long)c->xfer_us_total);
	TRXLOG(level, "core hist: %u %u %u %u %u %u %u", (unsigned int)c->prof_wait_hist[0],
	       (unsigned int)c->prof_wait_hist[1], (unsigned int)c->prof_wait_hist[2],
	       (unsigned int)c->prof_wait_hist[3], (unsigned int)c->prof_wait_hist[4],
	       (unsigned int)c->prof_wait_hist[5], (unsigned int)c->prof_wait_hist[6]);
	TRXLOG(level,
	       "core errors: crc=%u timeout=%u io=%u trx_err=%u tid_resync=%u low_free=%u "
	       "retry=%u lost_status=%u late_status=%u stale_status=%u | side_blocks=%u",
	       (unsigned int)c->crc_errors, (unsigned int)c->timeouts, (unsigned int)c->io_errors,
	       (unsigned int)c->trx_errors, (unsigned int)c->tid_resyncs,
	       (unsigned int)c->low_free_blocks, (unsigned int)c->transport_retries,
	       (unsigned int)c->lost_status, (unsigned int)c->late_status_n,
	       (unsigned int)c->stale_status, (unsigned int)c->unexpected_blocks);
}

int trx_spi_core_read_block(struct trx_spi_core *c, uint8_t *out, uint16_t *out_len)
{
	uint8_t rx[TRX_SPIBLOCK_SIZE];
	uint16_t rx_actual = 0;
	struct resp_info info;
	int ret;

	ret = read_response(c, rx, &rx_actual);
	if (ret < 0) {
		return ret;
	}
	if (!parse_response(rx, rx_actual, &info)) {
		c->crc_errors++;
		TRXLOG(TRXLOG_ERROR,
		       "async read: response failed validation (crc_errors=%u, last probe %02X "
		       "%02X %02X %02X)",
		       (unsigned int)c->crc_errors, c->last_probe[0], c->last_probe[1],
		       c->last_probe[2], c->last_probe[3]);
		return TRXSPI_ERR_CRC;
	}
	note_response(c, &info);
	if (info.error) {
		/* Not stream data: e.g. a late TID_UNEXPECTED for an earlier request */
		(void)note_error_block(c, &rx[TRX_HEADER_SIZE], info.payload_len);
		*out_len = 0;
		return TRXSPI_OK;
	}
	TRXLOG(TRXLOG_DEBUG, "async read: %u payload bytes (tid_tx=%u free=%u)",
	       (unsigned int)info.payload_len, (unsigned int)info.tid_tx,
	       (unsigned int)info.free_blocks);
	if (info.payload_len > 0) {
		memcpy(out, &rx[TRX_HEADER_SIZE], info.payload_len);
	}
	*out_len = info.payload_len;
	return TRXSPI_OK;
}
