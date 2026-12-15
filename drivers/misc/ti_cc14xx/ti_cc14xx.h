/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ZEPHYR_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_
#define ZEPHYR_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/slist.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx.h>

#define TI_CC14XX_HDR_LEN  sizeof(union ti_cc14xx_transaction_header)
#define TI_CC14XX_CRC_LEN  sizeof(uint16_t)
#define TI_CC14XX_MAX_TLEN (TI_CC14XX_SPI_BLOCK_SIZE - TI_CC14XX_HDR_LEN - TI_CC14XX_CRC_LEN)
#define TI_CC14XX_CRC_SEED 0xFFFFU

/* Records start on a 32-bit boundary inside the payload */
#define TI_CC14XX_PADDING(len) (ROUND_UP(len, 4U) - (len))

/* The TID fields are 4 bits wide and TID 0 is never used */
#define TI_CC14XX_TID_FIRST 1U
#define TI_CC14XX_TID_LAST  15U

/* The free field is 4 bits wide: the TRX reports 15 when it has 15 or more */
#define TI_CC14XX_MAX_TRX_BLOCKS 15U

#define TI_CC14XX_NUM_CONTAINERS    8U
#define TI_CC14XX_MAX_TX_CONTAINERS 3U
#define TI_CC14XX_NUM_STATUS_MAPS   15U

BUILD_ASSERT(TI_CC14XX_NUM_STATUS_MAPS > TI_CC14XX_MAX_COMMANDS,
	     "a command store with a submit must fit in the status maps");
#define TI_CC14XX_RESERVED_ID 0xFFU

/* The TRX boots this long after it first reports ready, also after a wake */
#define TI_CC14XX_BOOT_DELAY_MS 30U

#define TI_CC14XX_STREAM_CHUNK (TI_CC14XX_MAX_TLEN - sizeof(struct ti_cc14xx_req_stream_store))
/* Config data must be whole 32-bit words in each fragment */
#define TI_CC14XX_CONFIG_CHUNK                                                                     \
	ROUND_DOWN(TI_CC14XX_MAX_TLEN - sizeof(struct ti_cc14xx_req_config_store), 4U)

/* Read on INT: enough for a header, two last status records and the CRC */
#define TI_CC14XX_INT_PROBE_LEN                                                                    \
	(TI_CC14XX_HDR_LEN + TI_CC14XX_CRC_LEN + 2U * sizeof(struct ti_cc14xx_req_last_status))

enum ti_cc14xx_state {
	TI_CC14XX_STATE_CLOSED,
	TI_CC14XX_STATE_OPENING,
	TI_CC14XX_STATE_OPEN,
	TI_CC14XX_STATE_CLOSING,
};

enum ti_cc14xx_stream_type {
	TI_CC14XX_STREAM_TX,
	TI_CC14XX_STREAM_RX,
	TI_CC14XX_STREAM_TX_START,
	TI_CC14XX_STREAM_TX_CONT,
	TI_CC14XX_STREAM_TX_END,
};

/* Matches a last status from the TRX to the request it answers */
struct ti_cc14xx_status_map {
	sys_snode_t node;
	/* TI_CC14XX_REQ_INVALID when free */
	uint8_t req;
	/* More-data bit of a fragment, or the requested power mode */
	uint8_t md;
	uint8_t id;
	/* Transaction ID of the block that carried the request */
	uint8_t tid;
	ti_cc14xx_callback_t cb;
	/* Taken with the request, so the answer reports the request it belongs to */
	const void *ctx;
	uint64_t events;
	/* Generation of the configuration store this request belongs to */
	uint32_t gen;
};

struct ti_cc14xx_container {
	sys_snode_t node;
	sys_slist_t maps;
	sys_snode_t *start_map;
	uint8_t index;
	uint8_t start_index;
	/* Clear while the block is in the slab, for the double free check */
	bool in_use;
	/* Taken back from the TX queue: it holds requests already accepted */
	bool reused;
	bool has_time_req;
	union {
		union ti_cc14xx_transaction_header header;
		uint8_t raw[TI_CC14XX_SPI_BLOCK_SIZE];
	} blk;
};

struct ti_cc14xx_cmd {
	uint8_t slot;
	uint64_t events;
	const struct ti_cc14xx_req_cmd_store *store;
	ti_cc14xx_callback_t cb;
};

struct ti_cc14xx_stream {
	uint8_t id;
	uint8_t type;
	uint8_t retention;
	uint16_t len;
	/* Next byte to send, or to receive */
	uint16_t index;
	/* The SPI worker sends up to here; the TRX asks for the rest */
	uint16_t limit;
	uint64_t events;
	ti_cc14xx_callback_t cb;
	const uint8_t *data;
	/* Set for RX streams only */
	uint8_t *rx_buf;
};

struct ti_cc14xx_cfg_entry {
	uint8_t id;
	bool persisted;
	uint16_t len;
	uint32_t reference;
	/* Tells one store of this ID from the next, also with the same reference */
	uint32_t gen;
	uint64_t events;
	ti_cc14xx_callback_t cb;
	const uint8_t *data;
};

struct ti_cc14xx_config {
	struct spi_dt_spec spi;
	struct gpio_dt_spec reset_gpio;
	struct gpio_dt_spec int_gpio;
	k_thread_stack_t *stack;
	size_t stack_size;
};

struct ti_cc14xx_data {
	const struct device *dev;
	struct k_spinlock lock;
	/* enum ti_cc14xx_state */
	atomic_t state;
	/* Held by the API call in progress; close takes it to wait for that call */
	struct k_sem api_sem;

	struct k_mem_slab slab;
	struct ti_cc14xx_container pool[TI_CC14XX_NUM_CONTAINERS];

	struct k_work_q workq;
	struct k_work work;
	/* Sends the fragments of the streams in stream_pending */
	struct k_work stream_work;
	/* Ends the session on the worker: a late request, or a time sync not answered */
	struct k_work_delayable lost_work;
	atomic_t stream_pending;
	struct k_timer ready_timer;
	struct gpio_callback int_cb;
	/* The ready timer runs and transfers may be queued */
	bool spi_open;
	/* New transfers may start */
	bool xfer_enabled;
	/* A transaction is queued or holds the bus */
	bool xfer_active;
	/* CS may be asserted */
	bool trx_ready;
	/* The link is lost: nothing is queued or sent until close and open */
	bool link_down;
	/* The transport error of this loss went to the application */
	bool loss_reported;
	/* INT asserted since the last transaction started */
	bool int_pending;
	struct ti_cc14xx_container *xfer_tx;
	struct ti_cc14xx_container *xfer_rx;
	/* Bytes of the first read of a transaction */
	uint8_t xfer_len;
	/* Clocked out when RX is longer than TX */
	uint8_t tx_zero[TI_CC14XX_SPI_BLOCK_SIZE];

	ti_cc14xx_callback_t general_cb;
	ti_cc14xx_callback_t capture_time_cb;
	/* From ti_cc14xx_start_time_sync() until its answer, or the loss of the link */
	bool time_sync_pending;
	k_timepoint_t time_sync_end;
	/* Counts the calls, so each one arms the deadline of its own request only */
	uint32_t time_sync_gen;
	/* Block of ti_cc14xx_wake() until it has been on the bus, and how that went */
	struct ti_cc14xx_container *wake_tx;
	bool wake_ok;
	/* ti_cc14xx_wake() waits for the result of its block */
	bool wake_wait;
	uint32_t cfg_gen;
	void *user_data;
	uint8_t tid_tx;
	uint8_t tid_ack;
	uint8_t free_trx_blocks;
	uint8_t free_tx_containers;
	sys_slist_t tx_queue;
	sys_slist_t status_queue;
	uint8_t map_index;
	struct ti_cc14xx_status_map maps[TI_CC14XX_NUM_STATUS_MAPS];
	struct ti_cc14xx_cmd cmds[TI_CC14XX_MAX_COMMANDS];
	struct ti_cc14xx_stream streams[TI_CC14XX_MAX_STREAMS];
	struct ti_cc14xx_cfg_entry configs[TI_CC14XX_MAX_CONFIGS];

	struct k_sem open_sem;
	bool open_pending;
	int open_err;
	uint32_t open_remaining;
};

static inline bool ti_cc14xx_host_active(struct ti_cc14xx_data *data)
{
	atomic_val_t state = atomic_get(&data->state);

	return (state == TI_CC14XX_STATE_OPENING) || (state == TI_CC14XX_STATE_OPEN);
}

/* ti_cc14xx.c */
struct ti_cc14xx_container *ti_cc14xx_pool_alloc(const struct device *dev);
bool ti_cc14xx_pool_free_locked(const struct device *dev, struct ti_cc14xx_container *c);
struct ti_cc14xx_container *ti_cc14xx_next_container_locked(const struct device *dev);
void ti_cc14xx_free_container(const struct device *dev, struct ti_cc14xx_container *c);
struct ti_cc14xx_status_map *ti_cc14xx_pop_status_map(const struct device *dev);
struct ti_cc14xx_status_map *ti_cc14xx_peek_status_map(const struct device *dev);
void ti_cc14xx_free_status_map(const struct device *dev, struct ti_cc14xx_status_map *map);
struct ti_cc14xx_cmd *ti_cc14xx_resolve_cmd(const struct device *dev, uint8_t slot);
struct ti_cc14xx_stream *ti_cc14xx_resolve_stream(const struct device *dev, uint8_t id);
struct ti_cc14xx_cfg_entry *ti_cc14xx_resolve_config(const struct device *dev, uint8_t id);
void ti_cc14xx_register_config_locked(const struct device *dev, uint8_t id, const uint8_t *buf,
				      uint16_t len, uint32_t reference, bool persisted,
				      ti_cc14xx_callback_t cb, uint64_t events);
void ti_cc14xx_send_streams(const struct device *dev);
void ti_cc14xx_reset_link(const struct device *dev);
void ti_cc14xx_power_down_locked(const struct device *dev);
void ti_cc14xx_drop_pending_locked(const struct device *dev);
void ti_cc14xx_on_cs_deassert(const struct device *dev, struct ti_cc14xx_container *tx);

/* ti_cc14xx_spi.c */
int ti_cc14xx_spi_init(const struct device *dev);
int ti_cc14xx_spi_open(const struct device *dev);
void ti_cc14xx_spi_close(const struct device *dev);
void ti_cc14xx_spi_kick_locked(const struct device *dev);

/* ti_cc14xx_rx.c */
void ti_cc14xx_link_lost(const struct device *dev);
void ti_cc14xx_lost_work(struct k_work *work);
void ti_cc14xx_rx_process(const struct device *dev, struct ti_cc14xx_container *tx,
			  struct ti_cc14xx_container *rx, bool ok);

#endif /* ZEPHYR_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_ */
