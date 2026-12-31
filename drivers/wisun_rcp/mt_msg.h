/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal MT message layer for the Zephyr Wi-SUN RCP host.
 *
 * Source-compatible with the subset of the TI Linux host's mt_msg.h
 * that the TI host-side RCP code
 * (ti_wisunfan/rcp/rcp_host.c) uses. Wire format is identical to the Linux
 * host with frame_sync = true, len_2bytes = true, include_chksum = true:
 *
 *     0xFE | len (LE16) | cmd0 | cmd1 | payload[len] | FCS (XOR of len..payload)
 *
 * Differences from Linux: messages come from a fixed pool of
 * CONFIG_WISUN_RCP_HOST_MT_MSG_COUNT entries of CONFIG_WISUN_RCP_HOST_MT_MSG_SIZE
 * bytes (instead of 4 KB heap buffers), there is no rx thread (the TRX link
 * thread feeds bytes in), no fragmentation (len_2bytes) and no SRSP wait (the
 * Linux host does not wait for SRSPs either).
 */

#ifndef WISUN_RCP_HOST_MT_MSG_H_
#define WISUN_RCP_HOST_MT_MSG_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum mt_msg_type {
	MT_MSG_TYPE_unknown,
	MT_MSG_TYPE_sreq,
	MT_MSG_TYPE_srsp,
	MT_MSG_TYPE_poll,
	MT_MSG_TYPE_areq,
	MT_MSG_TYPE_sreq_stack,
	MT_MSG_TYPE_srsp_stack,
	MT_MSG_TYPE_poll_stack,
	MT_MSG_TYPE_areq_stack,
	MT_MSG_TYPE_sreq_frag_data,
	MT_MSG_TYPE_sreq_frag_ack,
	MT_MSG_TYPE_sreq_ext_status,
	MT_MSG_TYPE_srsp_frag_data,
	MT_MSG_TYPE_srsp_frag_ack,
	MT_MSG_TYPE_srsp_ext_status,
	MT_MSG_TYPE_areq_frag_data,
	MT_MSG_TYPE_areq_frag_ack,
	MT_MSG_TYPE_areq_ext_status,
};

struct mt_msg;

struct mt_msg_list {
	struct mt_msg *pHead;
	int count;
};

struct mt_msg_interface {
	const char *dbg_name;
	/** AREQ/SRSP messages received from the RCP, consumed by rcp_host.c */
	struct mt_msg_list rx_list;
};

struct mt_msg {
	struct mt_msg_interface *pSrcIface;
	struct mt_msg_interface *pDestIface;
	enum mt_msg_type m_type;
	int expected_len;
	int cmd0;
	int cmd1;
	bool is_error;
	int iobuf_idx;
	int iobuf_nvalid;
	int iobuf_idx_max;
	struct mt_msg *pListNext;
	const char *pLogPrefix;
	bool in_use;
	uint8_t *iobuf;
};

void MT_MSG_init(void);

struct mt_msg *MT_MSG_alloc(int len, int cmd0, int cmd1);
void MT_MSG_free(struct mt_msg *pMsg);
void MT_MSG_setSrcIface(struct mt_msg *pMsg, struct mt_msg_interface *pIface);
void MT_MSG_setDestIface(struct mt_msg *pMsg, struct mt_msg_interface *pIface);

/** Transmit; returns 1 on success, 0 on failure (Linux semantics) */
int MT_MSG_txrx(struct mt_msg *pMsg);

void MT_MSG_wrU8_DBG(struct mt_msg *pMsg, uint32_t value, const char *name);
void MT_MSG_wrU16_DBG(struct mt_msg *pMsg, uint32_t value, const char *name);
void MT_MSG_wrU32_DBG(struct mt_msg *pMsg, uint32_t value, const char *name);
void MT_MSG_wrBuf_DBG(struct mt_msg *pMsg, const void *pData, size_t nbytes, const char *name);

uint8_t MT_MSG_rdU8_DBG(struct mt_msg *pMsg, const char *name);
uint16_t MT_MSG_rdU16_DBG(struct mt_msg *pMsg, const char *name);
uint32_t MT_MSG_rdU32_DBG(struct mt_msg *pMsg, const char *name);
void MT_MSG_rdBuf_DBG(struct mt_msg *pMsg, void *pData, size_t nbytes, const char *name);
void MT_MSG_parseComplete(struct mt_msg *pMsg);

struct mt_msg *MT_MSG_LIST_remove(struct mt_msg_interface *pMI, struct mt_msg_list *pML,
				  int timeout_mSecs);

/** Feed raw bytes from the RCP into the frame parser (link thread context). */
void MT_MSG_rx_bytes(const uint8_t *data, size_t len);

/** Print the MT layer counters and buffer high-water marks into buf. */
void MT_MSG_stats_snprint(char *buf, size_t len);

/** Called for every AREQ queued on the rx list (provided by the application). */
extern void platformRcpAReqRxedSignal(uintptr_t arg);

#ifdef __cplusplus
}
#endif

#endif /* WISUN_RCP_HOST_MT_MSG_H_ */
