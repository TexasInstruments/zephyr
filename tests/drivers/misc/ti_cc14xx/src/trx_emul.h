/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TI_CC14XX_TEST_TRX_EMUL_H_
#define TI_CC14XX_TEST_TRX_EMUL_H_

#include <stdint.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx.h>

struct trx_emul_stats {
	uint32_t transactions;
	uint32_t second_reads;
	uint32_t blocks;
	uint32_t bad_blocks;
	uint32_t bad_crc;
	uint32_t bad_tid;
	uint32_t dropped;
	/* Streams received to their last fragment, and those out of order */
	uint32_t streams_done;
	uint32_t stream_errors;
	uint32_t requests[128];
};

void trx_emul_reset(const struct emul *target);
void trx_emul_set_status(const struct emul *target, uint8_t request, uint8_t status);
/* Add this many ping records after every answer, to lengthen the blocks */
void trx_emul_set_padding(const struct emul *target, uint8_t records);
/* Give no answer to the next request, as if the TRX lost it */
void trx_emul_drop_next_answer(const struct emul *target);
/* Send the next block with answers with a wrong CRC */
void trx_emul_corrupt_next(const struct emul *target);
void trx_emul_get_stats(const struct emul *target, struct trx_emul_stats *stats);

#endif /* TI_CC14XX_TEST_TRX_EMUL_H_ */
