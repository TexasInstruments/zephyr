/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef WISUN_RCP_HOST_TRX_LINK_ZEPHYR_H_
#define WISUN_RCP_HOST_TRX_LINK_ZEPHYR_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Receives the raw MT byte stream from the RCP (link thread context). */
typedef void (*trx_link_zephyr_rx_fn)(const uint8_t *data, size_t len);

/** Reset the TRX, start the link thread and handshake with the RCP firmware. */
int trx_link_zephyr_init(trx_link_zephyr_rx_fn sink);

/** Pulse RESET and wait for the TRX firmware to boot. */
void trx_link_zephyr_reset_trx(void);

/** Send MT bytes; blocks while the RCP NPI RX ring is full. Returns 0 or negative. */
int trx_link_zephyr_send(const uint8_t *data, size_t len);

void trx_link_zephyr_log_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* WISUN_RCP_HOST_TRX_LINK_ZEPHYR_H_ */
