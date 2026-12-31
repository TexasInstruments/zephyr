/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal MT message layer, see mt_msg.h.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zephyr/logging/log.h>

#include "mt_msg.h"
#include "trx_link_zephyr.h"

LOG_MODULE_DECLARE(wisun_rcp_host_link, CONFIG_WISUN_RCP_HOST_LINK_LOG_LEVEL);

#define MT_SOF          0xFEU
/* SOF + LEN(2) + CMD0 + CMD1 */
#define MT_HDR_LEN      5
#define MT_FCS_LEN      1
#define MT_PAYLOAD_OFS  MT_HDR_LEN
#define MT_MSG_SIZE     CONFIG_WISUN_RCP_HOST_MT_MSG_SIZE
#define MT_MSG_COUNT    CONFIG_WISUN_RCP_HOST_MT_MSG_COUNT
/* Short frames (confirms, responses, attribute sets) do not take a full-size buffer */
#define MT_SMALL_SIZE   CONFIG_WISUN_RCP_HOST_MT_SMALL_MSG_SIZE
#define MT_SMALL_COUNT  CONFIG_WISUN_RCP_HOST_MT_SMALL_MSG_COUNT
#define MT_POOL_COUNT   (MT_MSG_COUNT + MT_SMALL_COUNT)

/* MTRPC cmd0 type bits (bits 7..5) */
#define MT_CMD0_TYPE(c0)  (((c0) >> 5) & 0x03)
#define MT_CMD0_POLL      0
#define MT_CMD0_SREQ      1
#define MT_CMD0_AREQ      2
#define MT_CMD0_SRSP      3
/* Extended (fragmented) message bit */
#define MT_CMD0_EXTN      0x80

static uint8_t pool_buf[MT_MSG_COUNT][MT_MSG_SIZE] __aligned(4);
static uint8_t small_buf[MT_SMALL_COUNT][MT_SMALL_SIZE] __aligned(4);
/* Entries [0, MT_SMALL_COUNT) are the small buffers, the rest are full size */
static struct mt_msg pool[MT_POOL_COUNT];
static uint8_t pool_used[2];
static K_MUTEX_DEFINE(pool_lock);
static K_MUTEX_DEFINE(tx_lock);
static K_MUTEX_DEFINE(rx_list_lock);

/*
 * AREQs are signalled to the stack from a work item, not from the parser:
 * the parser runs in the TRX link thread with the SPI bus lock held, and
 * eventOS_event_send() takes platform_enter_critical(), which a stack thread
 * may hold while it waits for the bus to send an MT frame (lock inversion).
 */
static atomic_t areq_pending;
static void areq_signal_work_fn(struct k_work *work);
static K_WORK_DEFINE(areq_signal_work, areq_signal_work_fn);

static void areq_signal_work_fn(struct k_work *work)
{
	atomic_val_t n = atomic_set(&areq_pending, 0);

	ARG_UNUSED(work);
	/* One stack event per queued AREQ (processIncomingAresp pops one each) */
	while (n-- > 0) {
		platformRcpAReqRxedSignal(0);
	}
}

/* The single interface the RCP host talks through (referenced by rcp_host.c) */
static struct mt_msg_interface rcp_iface = {.dbg_name = "trxspi"};
struct mt_msg_interface *API_MAC_msg_interface = &rcp_iface;

static struct {
	uint32_t tx_frames;
	uint32_t tx_fail;
	uint32_t rx_frames;
	uint32_t rx_fcs_err;
	uint32_t rx_too_big;
	uint32_t rx_no_buf;
	uint32_t rx_srsp;
	uint32_t alloc_fail;
	uint32_t overflow;
	uint8_t small_max;
	uint8_t large_max;
} mt_stats;

void MT_MSG_init(void)
{
	for (int i = 0; i < MT_POOL_COUNT; i++) {
		if (i < MT_SMALL_COUNT) {
			pool[i].iobuf = small_buf[i];
			pool[i].iobuf_idx_max = MT_SMALL_SIZE;
		} else {
			pool[i].iobuf = pool_buf[i - MT_SMALL_COUNT];
			pool[i].iobuf_idx_max = MT_MSG_SIZE;
		}
		pool[i].in_use = false;
	}
	pool_used[0] = 0;
	pool_used[1] = 0;
	rcp_iface.rx_list.pHead = NULL;
	rcp_iface.rx_list.count = 0;
}

/* A whole frame of frame_len bytes (header, payload, FCS); a short one prefers a small buffer */
static struct mt_msg *pool_get(size_t frame_len)
{
	struct mt_msg *m = NULL;
	int first = (frame_len <= MT_SMALL_SIZE) ? 0 : MT_SMALL_COUNT;

	k_mutex_lock(&pool_lock, K_FOREVER);
	for (int i = first; i < MT_POOL_COUNT; i++) {
		if (!pool[i].in_use) {
			const int large = (i >= MT_SMALL_COUNT);

			m = &pool[i];
			m->in_use = true;
			pool_used[large]++;
			if (large) {
				mt_stats.large_max = MAX(mt_stats.large_max, pool_used[1]);
			} else {
				mt_stats.small_max = MAX(mt_stats.small_max, pool_used[0]);
			}
			break;
		}
	}
	k_mutex_unlock(&pool_lock);
	return m;
}

struct mt_msg *MT_MSG_alloc(int len, int cmd0, int cmd1)
{
	struct mt_msg *m;

	if (len >= 0 && (len + MT_HDR_LEN + MT_FCS_LEN) > MT_MSG_SIZE) {
		mt_stats.alloc_fail++;
		LOG_ERR("MT msg of %d bytes exceeds buffer %d", len, MT_MSG_SIZE);
		return NULL;
	}
	/* Unknown length: full-size buffer */
	m = pool_get(len >= 0 ? (size_t)(len + MT_HDR_LEN + MT_FCS_LEN) : MT_MSG_SIZE);
	if (m == NULL) {
		mt_stats.alloc_fail++;
		LOG_ERR("MT pool exhausted (%d + %d msgs)", MT_SMALL_COUNT, MT_MSG_COUNT);
		return NULL;
	}
	m->pSrcIface = NULL;
	m->pDestIface = NULL;
	m->m_type = MT_MSG_TYPE_unknown;
	m->expected_len = len;
	m->cmd0 = cmd0;
	m->cmd1 = cmd1;
	m->is_error = false;
	m->iobuf_idx = MT_PAYLOAD_OFS;
	m->iobuf_nvalid = 0;
	m->pListNext = NULL;
	m->pLogPrefix = NULL;
	return m;
}

void MT_MSG_free(struct mt_msg *pMsg)
{
	if (pMsg == NULL) {
		return;
	}
	k_mutex_lock(&pool_lock, K_FOREVER);
	if (pMsg->in_use) {
		pMsg->in_use = false;
		pool_used[(pMsg - pool) >= MT_SMALL_COUNT]--;
	}
	k_mutex_unlock(&pool_lock);
}

void MT_MSG_setSrcIface(struct mt_msg *pMsg, struct mt_msg_interface *pIface)
{
	pMsg->pSrcIface = pIface;
}

void MT_MSG_setDestIface(struct mt_msg *pMsg, struct mt_msg_interface *pIface)
{
	pMsg->pDestIface = pIface;
}

/* ----------------------------------------------------------- write side */

static void wr_bytes(struct mt_msg *m, const void *p, size_t n)
{
	if (m->is_error) {
		return;
	}
	if ((size_t)m->iobuf_idx + n + MT_FCS_LEN > (size_t)m->iobuf_idx_max) {
		m->is_error = true;
		mt_stats.overflow++;
		LOG_ERR("MT write overflow (%s)", m->pLogPrefix ? m->pLogPrefix : "?");
		return;
	}
	if (p != NULL) {
		memcpy(&m->iobuf[m->iobuf_idx], p, n);
	} else {
		memset(&m->iobuf[m->iobuf_idx], 0, n);
	}
	m->iobuf_idx += (int)n;
}

void MT_MSG_wrU8_DBG(struct mt_msg *pMsg, uint32_t value, const char *name)
{
	uint8_t b = (uint8_t)value;

	ARG_UNUSED(name);
	wr_bytes(pMsg, &b, 1);
}

void MT_MSG_wrU16_DBG(struct mt_msg *pMsg, uint32_t value, const char *name)
{
	uint8_t b[2] = {(uint8_t)value, (uint8_t)(value >> 8)};

	ARG_UNUSED(name);
	wr_bytes(pMsg, b, sizeof(b));
}

void MT_MSG_wrU32_DBG(struct mt_msg *pMsg, uint32_t value, const char *name)
{
	uint8_t b[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
			(uint8_t)(value >> 24)};

	ARG_UNUSED(name);
	wr_bytes(pMsg, b, sizeof(b));
}

void MT_MSG_wrBuf_DBG(struct mt_msg *pMsg, const void *pData, size_t nbytes, const char *name)
{
	ARG_UNUSED(name);
	wr_bytes(pMsg, pData, nbytes);
}

/* ------------------------------------------------------------ read side */

static bool rd_bytes(struct mt_msg *m, void *p, size_t n)
{
	if (m->is_error || (size_t)m->iobuf_idx + n > (size_t)m->iobuf_nvalid) {
		m->is_error = true;
		if (p != NULL) {
			memset(p, 0, n);
		}
		return false;
	}
	if (p != NULL) {
		memcpy(p, &m->iobuf[m->iobuf_idx], n);
	}
	m->iobuf_idx += (int)n;
	return true;
}

uint8_t MT_MSG_rdU8_DBG(struct mt_msg *pMsg, const char *name)
{
	uint8_t b = 0;

	ARG_UNUSED(name);
	(void)rd_bytes(pMsg, &b, 1);
	return b;
}

uint16_t MT_MSG_rdU16_DBG(struct mt_msg *pMsg, const char *name)
{
	uint8_t b[2];

	ARG_UNUSED(name);
	(void)rd_bytes(pMsg, b, sizeof(b));
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

uint32_t MT_MSG_rdU32_DBG(struct mt_msg *pMsg, const char *name)
{
	uint8_t b[4];

	ARG_UNUSED(name);
	(void)rd_bytes(pMsg, b, sizeof(b));
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
	       ((uint32_t)b[3] << 24);
}

void MT_MSG_rdBuf_DBG(struct mt_msg *pMsg, void *pData, size_t nbytes, const char *name)
{
	ARG_UNUSED(name);
	(void)rd_bytes(pMsg, pData, nbytes);
}

void MT_MSG_parseComplete(struct mt_msg *pMsg)
{
	if (pMsg->iobuf_idx > pMsg->iobuf_nvalid) {
		pMsg->is_error = true;
		LOG_WRN("MT parse overrun cmd0=0x%02x cmd1=0x%02x", pMsg->cmd0, pMsg->cmd1);
	}
}

/* ------------------------------------------------------------------- TX */

int MT_MSG_txrx(struct mt_msg *pMsg)
{
	uint8_t fcs = 0;
	int payload_len;
	int r;

	if (pMsg == NULL || pMsg->is_error) {
		mt_stats.tx_fail++;
		return 0;
	}

	payload_len = pMsg->iobuf_idx - MT_PAYLOAD_OFS;
	if (pMsg->expected_len >= 0 && pMsg->expected_len != payload_len) {
		LOG_WRN("MT %s: expected len %d, written %d",
			pMsg->pLogPrefix ? pMsg->pLogPrefix : "", pMsg->expected_len, payload_len);
	}

	pMsg->iobuf[0] = MT_SOF;
	pMsg->iobuf[1] = (uint8_t)payload_len;
	pMsg->iobuf[2] = (uint8_t)(payload_len >> 8);
	pMsg->iobuf[3] = (uint8_t)pMsg->cmd0;
	pMsg->iobuf[4] = (uint8_t)pMsg->cmd1;
	for (int i = 1; i < MT_PAYLOAD_OFS + payload_len; i++) {
		fcs ^= pMsg->iobuf[i];
	}
	pMsg->iobuf[MT_PAYLOAD_OFS + payload_len] = fcs;
	pMsg->iobuf_nvalid = MT_PAYLOAD_OFS + payload_len + MT_FCS_LEN;
	pMsg->m_type = (MT_CMD0_TYPE(pMsg->cmd0) == MT_CMD0_SREQ) ? MT_MSG_TYPE_sreq
								    : MT_MSG_TYPE_areq;

	k_mutex_lock(&tx_lock, K_FOREVER);
	r = trx_link_zephyr_send(pMsg->iobuf, (size_t)pMsg->iobuf_nvalid);
	k_mutex_unlock(&tx_lock);

	if (r < 0) {
		mt_stats.tx_fail++;
		LOG_ERR("MT tx %s failed (%d)", pMsg->pLogPrefix ? pMsg->pLogPrefix : "", r);
		return 0;
	}
	mt_stats.tx_frames++;
	LOG_DBG("MT tx %s cmd0=0x%02x cmd1=0x%02x len=%d",
		pMsg->pLogPrefix ? pMsg->pLogPrefix : "", pMsg->cmd0, pMsg->cmd1, payload_len);
	return 1;
}

/* ------------------------------------------------------------------- RX */

static void rx_list_append(struct mt_msg *m)
{
	struct mt_msg **pp;

	k_mutex_lock(&rx_list_lock, K_FOREVER);
	m->pListNext = NULL;
	pp = &rcp_iface.rx_list.pHead;
	while (*pp != NULL) {
		pp = &(*pp)->pListNext;
	}
	*pp = m;
	rcp_iface.rx_list.count++;
	k_mutex_unlock(&rx_list_lock);
}

struct mt_msg *MT_MSG_LIST_remove(struct mt_msg_interface *pMI, struct mt_msg_list *pML,
				  int timeout_mSecs)
{
	struct mt_msg *m;

	ARG_UNUSED(pMI);
	ARG_UNUSED(timeout_mSecs);
	k_mutex_lock(&rx_list_lock, K_FOREVER);
	m = pML->pHead;
	if (m != NULL) {
		pML->pHead = m->pListNext;
		pML->count--;
		m->pListNext = NULL;
	}
	k_mutex_unlock(&rx_list_lock);
	return m;
}

/* Frame parser state (link thread only) */
static enum { RX_SOF, RX_LEN0, RX_LEN1, RX_BODY } rx_state = RX_SOF;
static uint16_t rx_len;
static uint32_t rx_have;
static struct mt_msg *rx_msg;
static bool rx_discard;

static void rx_finish(void)
{
	struct mt_msg *m = rx_msg;
	uint8_t fcs = 0;
	int total = MT_PAYLOAD_OFS + rx_len;

	rx_msg = NULL;
	if (m == NULL) {
		return;
	}
	for (int i = 1; i < total; i++) {
		fcs ^= m->iobuf[i];
	}
	if (fcs != m->iobuf[total]) {
		mt_stats.rx_fcs_err++;
		LOG_WRN("MT rx FCS error (cmd0=0x%02x cmd1=0x%02x len=%u)", m->iobuf[3],
			m->iobuf[4], rx_len);
		MT_MSG_free(m);
		return;
	}
	m->cmd0 = m->iobuf[3];
	m->cmd1 = m->iobuf[4];
	m->expected_len = rx_len;
	m->iobuf_idx = MT_PAYLOAD_OFS;
	m->iobuf_nvalid = total;
	m->pSrcIface = &rcp_iface;
	mt_stats.rx_frames++;

	switch (MT_CMD0_TYPE(m->cmd0)) {
	case MT_CMD0_AREQ:
		m->m_type = (m->cmd0 & MT_CMD0_EXTN) ? MT_MSG_TYPE_areq_frag_data
						      : MT_MSG_TYPE_areq;
		rx_list_append(m);
		LOG_DBG("MT rx AREQ cmd0=0x%02x cmd1=0x%02x len=%u", m->cmd0, m->cmd1, rx_len);
		atomic_inc(&areq_pending);
		(void)k_work_submit(&areq_signal_work);
		break;
	case MT_CMD0_SRSP:
		/* rcp_host.c never waits for SRSPs (the Linux host ignores them too) */
		mt_stats.rx_srsp++;
		if (rx_len >= 1 && m->iobuf[MT_PAYLOAD_OFS] != 0) {
			LOG_WRN("RCP SRSP cmd1=0x%02x status 0x%02x", m->cmd1,
				m->iobuf[MT_PAYLOAD_OFS]);
		}
		MT_MSG_free(m);
		break;
	default:
		LOG_WRN("MT rx unexpected type cmd0=0x%02x", m->cmd0);
		MT_MSG_free(m);
		break;
	}
}

void MT_MSG_rx_bytes(const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		const uint8_t b = data[i];

		switch (rx_state) {
		case RX_SOF:
			if (b == MT_SOF) {
				rx_state = RX_LEN0;
			}
			break;
		case RX_LEN0:
			rx_len = b;
			rx_state = RX_LEN1;
			break;
		case RX_LEN1:
			rx_len |= (uint16_t)b << 8;
			rx_have = 0;
			rx_discard = false;
			if ((MT_PAYLOAD_OFS + rx_len + MT_FCS_LEN) > MT_MSG_SIZE) {
				mt_stats.rx_too_big++;
				LOG_ERR("MT rx frame of %u bytes exceeds buffer %d", rx_len,
					MT_MSG_SIZE);
				rx_discard = true;
			} else {
				rx_msg = pool_get(MT_PAYLOAD_OFS + rx_len + MT_FCS_LEN);
				if (rx_msg == NULL) {
					mt_stats.rx_no_buf++;
					LOG_ERR("MT rx: no free message, frame dropped");
					rx_discard = true;
				} else {
					rx_msg->iobuf[0] = MT_SOF;
					rx_msg->iobuf[1] = (uint8_t)rx_len;
					rx_msg->iobuf[2] = (uint8_t)(rx_len >> 8);
				}
			}
			rx_state = RX_BODY;
			break;
		case RX_BODY: {
			/* cmd0 + cmd1 + payload + fcs: can be more than 16 bits hold */
			const uint32_t body = 2U + (uint32_t)rx_len + 1U;

			if (!rx_discard) {
				rx_msg->iobuf[3 + rx_have] = b;
			}
			rx_have++;
			if (rx_have >= body) {
				if (!rx_discard) {
					rx_finish();
				}
				rx_state = RX_SOF;
			}
			break;
		}
		}
	}
}

void MT_MSG_stats_snprint(char *buf, size_t len)
{
	snprintk(buf, len,
		 "tx=%u tx_fail=%u rx=%u fcs_err=%u too_big=%u no_buf=%u srsp=%u alloc_fail=%u "
		 "overflow=%u | buffers in use now/most/all: small %u/%u/%d, large %u/%u/%d",
		 mt_stats.tx_frames, mt_stats.tx_fail, mt_stats.rx_frames, mt_stats.rx_fcs_err,
		 mt_stats.rx_too_big, mt_stats.rx_no_buf, mt_stats.rx_srsp, mt_stats.alloc_fail,
		 mt_stats.overflow, pool_used[0], mt_stats.small_max, MT_SMALL_COUNT, pool_used[1],
		 mt_stats.large_max, MT_MSG_COUNT);
}
