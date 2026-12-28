/******************************************************************************
 @file trx_spi_core.h

 @brief Hardware independent TRX SPI master protocol core (framing, CRC,
	transaction IDs, request/response handling).

 Wire format (matches loki-trx-rcp-wisun source/ti/trx/TRX.h and the tested
 loki-trx-host host_lite master):

   Host -> TRX : [byte0=0][len][tid_tx:4 | tid_ack:4 (low nibble = tid_tx)][0]
		 [payload (len bytes, padded to a 4-byte multiple)][crc16 MSB first]
   TRX -> Host : [free:4|res|error|data_rdy_n|chip_rdy_n][len][tid_tx|tid_ack][status]
		 [payload][crc16 MSB first]
   CRC16-CCITT-FALSE (poly 0x1021, init 0xFFFF) over header + payload.

 The core does no I/O itself: all bus access goes through trx_spi_ops, so the
 same code runs against the real spidev/GPIO layer (linux_spi.c) and against
 a fake TRX in the PC unit test (test/spi/test_spi_link.c).

 This file is not thread safe: the caller serializes calls.
 *****************************************************************************/
#if !defined(TRX_SPI_CORE_H)
#define TRX_SPI_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "trx_spi_log.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TRX_SPIBLOCK_SIZE        128
#define TRX_HEADER_SIZE          4
#define TRX_CRC_SIZE             2
#define TRX_MAX_PAYLOAD_SIZE     (TRX_SPIBLOCK_SIZE - TRX_HEADER_SIZE - TRX_CRC_SIZE)
/*
 * Bytes clocked for the read of a response block: always a whole block.
 * Reading only the header first and the rest in a second CS cycle is not
 * reliable: the TRX sometimes takes a short block as delivered after the
 * header read, and the second read then returns an idle bus or the start of
 * the next block (seen as "rx block truncated", CRC errors and lost blocks,
 * about once in 30 short blocks). The TRX idles MISO high after the block.
 */
#define TRX_READ_PROBE_LEN       TRX_SPIBLOCK_SIZE
/* First part of a read done with ops.read_block: header, a lone LastStatus and the CRC
 * (4 + 4 + 2 bytes) fit, so the status of a request costs 12 bytes instead of 128. */
#define TRX_READ_HEAD_LEN        12
/* How long a request waits for its LastStatus before the host stops waiting and asks the
 * TRX whether the request arrived (settle() in trx_spi_core.c). The TRX builds the
 * LastStatus when it executes the request, so it normally follows within a few
 * milliseconds; "status_wait_max" in the statistics is the longest wait seen. A request
 * that was lost on the bus is never answered, and until the host notices, it holds the bus
 * lock while received frames pile up: with a wait of 1 s, one lost request in fifty cost a
 * quarter of all pings. A wait that is too short is harmless: settle() finds out that the
 * request was executed and its late LastStatus is still used. */
#define TRX_STATUS_WAIT_MS       100
/* Upper bound of response blocks read in that time */
#define TRX_RESPONSE_DRAIN_MAX   64
/* How long the host waits for the TRX to answer at all (INT asserted): the probe of
 * settle(), and a LastStatus that the TRX sends late (after a radio setup) */
#define TRX_INT_TIMEOUT_MS       1000
/* A single SPI transfer slower than this is reported (USB/scheduling problem) */
#define TRX_SLOW_XFER_US         20000
/* Guard between two CS cycles (the TRX recovers its RX CRC engine after CS-high) */
#define TRX_CS_REASSERT_GUARD_US 50

#define TRX_HDR0_FREE_MASK   0x0F
#define TRX_HDR0_ERROR_MASK  0x20
#define TRX_HDR0_DRDY_N_MASK 0x40
#define TRX_HDR0_CRDY_N_MASK 0x80
#define TRX_TID_MAX          15
#define TRX_MIN_FREE_BLOCKS  2

#define TRX_REQ_LAST_STATUS                1
#define TRX_REQ_TRANSPORT_ERROR            2
#define TRX_REQ_UTIL_TIME                  64
#define TRX_TRANSPORT_ERROR_CRC             0
#define TRX_TRANSPORT_ERROR_TID_UNEXPECTED 3

/* Return codes */
#define TRXSPI_OK          0
#define TRXSPI_ERR_IO      (-1) /* bus / argument failure */
#define TRXSPI_ERR_CRC     (-2) /* CRC error or malformed response */
#define TRXSPI_ERR_DEVICE  (-3) /* TRX reported a transport error */
#define TRXSPI_ERR_TIMEOUT (-4) /* no response / no LastStatus */

/*! Bus access supplied by the platform layer */
struct trx_spi_ops {
	/*! One CS cycle clocking len bytes. tx may be NULL (zeros are sent). */
	int (*transfer)(void *ctx, const uint8_t *tx, uint8_t *rx, uint16_t len);
	/*! true while the TRX holds INT low (a response block is pending) */
	bool (*int_asserted)(void *ctx);
	/*! Wait until INT is asserted. Returns 0 if asserted, negative on timeout */
	int (*wait_int)(void *ctx, uint32_t timeout_ms);
	/*! sleep for us microseconds */
	void (*delay_us)(void *ctx, uint32_t us);
	/*!
	 * Optional (NULL: every read clocks a whole block). One CS cycle that reads a
	 * response block of unknown length: clocks head bytes, takes the payload length
	 * from byte 1 and, with CS still asserted, clocks the rest of the block (never
	 * more than max bytes in total). *got is the number of bytes read. The TRX sees
	 * one transaction of exactly the block length, so nothing is read twice.
	 */
	int (*read_block)(void *ctx, uint8_t *rx, uint16_t head, uint16_t max, uint16_t *got);
};

/*! Receives the payload of every response block that is not a LastStatus */
typedef void (*trx_spi_block_cb)(void *user, const uint8_t *payload, uint16_t len);

struct trx_spi_core {
	struct trx_spi_ops ops;
	void *ctx;
	trx_spi_block_cb block_cb;
	void *block_user;
	uint8_t host_tid_tx;   /* next TID to send (1..15) */
	uint8_t trx_tid_rx;    /* last TID received from the TRX, echoed as tid_ack */
	uint8_t last_tid_sent; /* TID of the most recent request block (for LastStatus matching) */
	uint8_t free_blocks;
	bool trx_error;
	uint32_t crc_errors;
	/* Header of the last probe read that was extended to a full block */
	uint8_t last_probe[4];
	uint32_t tid_resyncs;
	uint32_t unexpected_blocks;
	/* Statistics (see trx_spi_core_log_stats) */
	uint64_t xfers; /* SPI transfers (CS cycles) */
	uint64_t xfer_bytes;
	uint64_t xfer_us_total;
	uint64_t xfer_us_max;
	uint32_t slow_xfers;
	uint32_t io_errors;
	uint32_t timeouts;        /* no response / no LastStatus */
	uint32_t trx_errors;      /* error blocks reported by the TRX */
	uint32_t transport_retries; /* request blocks that had to be sent or settled again */
	uint32_t lost_status;       /* requests executed whose LastStatus never arrived */
	uint32_t stale_status;      /* LastStatus blocks for an older TID, dropped */
	uint32_t late_status_n;     /* LastStatus that arrived after TRX_STATUS_WAIT_MS, used */
	uint32_t status_wait_us_max; /* longest wait for a LastStatus that arrived */
	uint64_t prof_xchg_us;       /* PROF: summed request-to-LastStatus time */
	uint64_t prof_int_wait_us;   /* PROF: summed wait for INT inside an exchange */
	uint32_t prof_xchg_n;
	uint32_t prof_wait_hist[7]; /* PROF: INT wait <200, <400, <800, <1600, <3200, <6400, more (us) */
	uint8_t late_status[4];     /* LastStatus of the request being settled, see settle() */
	bool late_valid;
	uint8_t tid_expected;       /* from the last TID_UNEXPECTED error block (0 = none) */
	uint8_t tid_rejected;
	uint32_t requests;        /* commands sent */
	uint32_t low_free_blocks; /* responses reporting < TRX_MIN_FREE_BLOCKS free blocks */
};

/*! Logs the counters at the given level */
void trx_spi_core_log_stats(const struct trx_spi_core *c, int level);

void trx_spi_core_init(struct trx_spi_core *c, const struct trx_spi_ops *ops, void *ctx,
		       trx_spi_block_cb cb, void *user);

/*! Reset the host side transaction state (TID counters) */
void trx_spi_core_reset_state(struct trx_spi_core *c);

/*!
 * Send one request block payload and return the payload of the LastStatus
 * response in rx (rx size >= TRX_MAX_PAYLOAD_SIZE). Any other response block
 * seen before the LastStatus is passed to block_cb.
 */
int trx_spi_core_send_command(struct trx_spi_core *c, const uint8_t *payload, uint8_t len,
			      uint8_t *rx, uint16_t *rx_len);

/*! Read one pending response block (INT asserted) into rx; payload length in rx_len */
int trx_spi_core_read_block(struct trx_spi_core *c, uint8_t *rx, uint16_t *rx_len);

uint16_t trx_spi_crc16(const uint8_t *data, uint16_t len);

#ifdef __cplusplus
}
#endif
#endif /* TRX_SPI_CORE_H */
