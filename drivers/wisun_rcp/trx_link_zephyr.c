/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr backend for the TRX SPI RCP link (trx_spi_core.c / trx_spi_link.c,
 * the same as in the TI Linux host).
 *
 * Owns the "ti,wisun-rcp" devicetree node directly: SPI, INT
 * (active low) and RESET. One service thread
 * drains INT-signalled response blocks; MT TX runs in the caller's thread and
 * shares the bus through a mutex, exactly like the Linux linux_spi.c layer.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/logging/log.h>
#include <stdarg.h>
#include <stdio.h>

#include "trx_spi_link.h"
#include "trx_link_zephyr.h"

LOG_MODULE_REGISTER(wisun_rcp_host_link, CONFIG_WISUN_RCP_HOST_LINK_LOG_LEVEL);

#define TRX_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(ti_wisun_rcp)

#if !DT_NODE_EXISTS(TRX_NODE)
#error "No ti,wisun-rcp node: see dts/bindings/misc/ti,wisun-rcp.yaml"
#endif

/* SPI_HOLD_ON_CS: CS stays asserted after a transfer until spi_release_dt(), which lets
 * ops_read_block() read the header of a block and then the rest of it in one CS cycle.
 * Only a GPIO chip select is sure to do that: without cs-gpios every read clocks a whole
 * block in one transfer. */
#define TRX_CS_HOLD DT_SPI_DEV_HAS_CS_GPIOS(TRX_NODE)

static const struct spi_dt_spec trx_spi =
	SPI_DT_SPEC_GET(TRX_NODE, SPI_OP_MODE_MASTER | SPI_TRANSFER_MSB | SPI_WORD_SET(8) |
					  (TRX_CS_HOLD ? SPI_HOLD_ON_CS : 0));
static const struct gpio_dt_spec trx_int = GPIO_DT_SPEC_GET(TRX_NODE, int_gpios);
static const struct gpio_dt_spec trx_reset = GPIO_DT_SPEC_GET(TRX_NODE, reset_gpios);

static struct trx_rcp_link link;
static struct gpio_callback int_cb;
static K_SEM_DEFINE(int_sem, 0, 1);
/* Second semaphore for a thread that waits for INT inside an exchange (it holds the
 * bus). With one shared semaphore the link thread (higher priority) took the wake-up,
 * then blocked on the bus lock, and the exchange slept its full 10 ms poll period. */
static K_SEM_DEFINE(xchg_sem, 0, 1);
static K_MUTEX_DEFINE(bus_lock);

static trx_link_zephyr_rx_fn rx_sink;

K_THREAD_STACK_DEFINE(link_stack, CONFIG_WISUN_RCP_HOST_LINK_STACK_SIZE);
static struct k_thread link_thread;

/* ---------------------------------------------------------------- logging */

static int log_level = TRXLOG_WARN;

void trx_spi_log_set(trx_log_fn fn, void *user, int level)
{
	ARG_UNUSED(fn);
	ARG_UNUSED(user);
	log_level = level;
}

int trx_spi_log_level(void)
{
	return log_level;
}

void trx_spi_log(int level, const char *fmt, ...)
{
	char buf[160];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);

	switch (level) {
	case TRXLOG_ERROR:
		LOG_ERR("%s", buf);
		break;
	case TRXLOG_WARN:
		LOG_WRN("%s", buf);
		break;
	case TRXLOG_INFO:
		LOG_INF("%s", buf);
		break;
	default:
		LOG_DBG("%s", buf);
		break;
	}
}

void trx_spi_log_hex(int level, const char *prefix, const uint8_t *data, uint16_t len)
{
	if (level <= TRXLOG_ERROR) {
		/* The bytes of a rejected block are the only evidence of what went wrong */
		LOG_HEXDUMP_ERR(data, len, prefix);
	} else if (level <= log_level) {
		LOG_HEXDUMP_DBG(data, len, prefix);
	}
}

uint64_t trx_spi_now_us(void)
{
	return k_ticks_to_us_floor64(k_uptime_ticks());
}

/* ------------------------------------------------------------ bus access */

static int ops_transfer(void *ctx, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	ARG_UNUSED(ctx);
	const struct spi_buf txb = {.buf = (void *)tx, .len = len};
	const struct spi_buf rxb = {.buf = rx, .len = len};
	const struct spi_buf_set txs = {.buffers = &txb, .count = 1};
	const struct spi_buf_set rxs = {.buffers = &rxb, .count = 1};

	int ret = spi_transceive_dt(&trx_spi, &txs, &rxs);

	(void)spi_release_dt(&trx_spi);
	return ret;
}

static int ops_read_block(void *ctx, uint8_t *rx, uint16_t head, uint16_t max, uint16_t *got)
{
	ARG_UNUSED(ctx);
	static const uint8_t zeros[TRX_SPIBLOCK_SIZE];
	struct spi_buf txb = {.buf = (void *)zeros, .len = head};
	struct spi_buf rxb = {.buf = rx, .len = head};
	const struct spi_buf_set txs = {.buffers = &txb, .count = 1};
	const struct spi_buf_set rxs = {.buffers = &rxb, .count = 1};
	int ret;

	*got = 0;
	if (head < TRX_HEADER_SIZE || head > max || max > sizeof(zeros)) {
		return -EINVAL;
	}
	ret = spi_transceive_dt(&trx_spi, &txs, &rxs);
	if (ret == 0) {
		const uint16_t full = (uint16_t)(TRX_HEADER_SIZE + rx[1] + TRX_CRC_SIZE);

		*got = head;
		/* A length beyond a block is bus noise or an idle TRX: the core rejects it */
		if (rx[1] <= TRX_MAX_PAYLOAD_SIZE && full > head && full <= max) {
			txb.len = (size_t)(full - head);
			rxb.buf = &rx[head];
			rxb.len = txb.len;
			ret = spi_transceive_dt(&trx_spi, &txs, &rxs);
			if (ret == 0) {
				*got = full;
			}
		}
	}
	(void)spi_release_dt(&trx_spi);
	return ret;
}

static bool ops_int_asserted(void *ctx)
{
	ARG_UNUSED(ctx);
	/* gpio_dt_spec carries GPIO_ACTIVE_LOW: 1 means the TRX pulls INT low */
	return gpio_pin_get_dt(&trx_int) == 1;
}

static int ops_wait_int(void *ctx, uint32_t timeout_ms)
{
	int64_t end = k_uptime_get() + timeout_ms;

	k_sem_reset(&xchg_sem);
	while (!ops_int_asserted(ctx)) {
		int64_t left = end - k_uptime_get();

		if (left <= 0) {
			return -1;
		}
		(void)k_sem_take(&xchg_sem, K_MSEC(MIN(left, 10)));
	}
	return 0;
}

static void ops_delay_us(void *ctx, uint32_t us)
{
	ARG_UNUSED(ctx);
	if (us >= 1000U) {
		k_sleep(K_USEC(us));
	} else {
		k_busy_wait(us);
	}
}

static const struct trx_spi_ops ops = {
	.transfer = ops_transfer,
	.int_asserted = ops_int_asserted,
	.wait_int = ops_wait_int,
	.delay_us = ops_delay_us,
	.read_block = TRX_CS_HOLD ? ops_read_block : NULL,
};

static void bus_lock_fn(void *user)
{
	ARG_UNUSED(user);
	k_mutex_lock(&bus_lock, K_FOREVER);
}

static void bus_unlock_fn(void *user)
{
	ARG_UNUSED(user);
	k_mutex_unlock(&bus_lock);
}

static void link_sink(void *user, const uint8_t *data, size_t len)
{
	ARG_UNUSED(user);
	if (rx_sink != NULL) {
		rx_sink(data, len);
	}
}

static void int_isr(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	k_sem_give(&xchg_sem);
	k_sem_give(&int_sem);
}

/* Blocks read back to back before the link thread lets lower-priority threads run */
#define LINK_SERVICE_RUN_MAX 32U

/* Drains every INT-signalled block. Runs in thread context (bottom half). */
static void link_thread_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	uint32_t empty_before;
	uint32_t run = 0;

	for (;;) {
		if (!ops_int_asserted(NULL)) {
			run = 0;
			/* Level-triggered semantics: re-check periodically in case an edge was missed */
			(void)k_sem_take(&int_sem, K_MSEC(50));
			continue;
		}
		empty_before = link.empty_service;
		if (trx_link_service(&link) < 0) {
			run = 0;
			k_sleep(K_MSEC(5));
		} else if (link.empty_service != empty_before || ++run >= LINK_SERVICE_RUN_MAX) {
			/* INT is asserted but the TRX had no block to give, or INT has stayed
			 * asserted for many blocks in a row (seen with a TRX that offered the
			 * same block again and again). A loop without a pause here keeps this
			 * thread running for good and every thread of lower priority (stack,
			 * application, logging) stops. Give them the CPU before the next try. */
			run = 0;
			k_sleep(K_MSEC(1));
		}
	}
}

/* Pulses RESET and waits for the TRX firmware to boot. The link thread must not run. */
static void reset_trx(void)
{
	/* reset-gpios is ACTIVE_HIGH in the board overlay: high = run, low = reset */
	(void)gpio_pin_set_dt(&trx_reset, 0);
	k_sleep(K_MSEC(10));
	(void)gpio_pin_set_dt(&trx_reset, 1);
	k_sleep(K_MSEC(CONFIG_WISUN_RCP_HOST_TRX_BOOT_MS));
	trx_spi_core_reset_state(&link.core);
}

/* Undoes a start that failed, so that trx_link_zephyr_init() can be called again */
static void link_stop(void)
{
	(void)gpio_pin_interrupt_configure_dt(&trx_int, GPIO_INT_DISABLE);
	(void)gpio_remove_callback_dt(&trx_int, &int_cb);
	/* With the bus locked the thread is not in a transfer and does not own the lock */
	bus_lock_fn(NULL);
	k_thread_abort(&link_thread);
	bus_unlock_fn(NULL);
}

/* ------------------------------------------------------------- public API */

int trx_link_zephyr_init(trx_link_zephyr_rx_fn sink)
{
	int ret;

	rx_sink = sink;

	if (!spi_is_ready_dt(&trx_spi) || !gpio_is_ready_dt(&trx_int) ||
	    !gpio_is_ready_dt(&trx_reset)) {
		LOG_ERR("TRX SPI/GPIO not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&trx_reset, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		return ret;
	}
	ret = gpio_pin_configure_dt(&trx_int, GPIO_INPUT);
	if (ret < 0) {
		return ret;
	}
	gpio_init_callback(&int_cb, int_isr, BIT(trx_int.pin));
	ret = gpio_add_callback_dt(&trx_int, &int_cb);
	if (ret < 0) {
		return ret;
	}
	ret = gpio_pin_interrupt_configure_dt(&trx_int, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		(void)gpio_remove_callback_dt(&trx_int, &int_cb);
		return ret;
	}

	trx_spi_log_set(NULL, NULL, CONFIG_WISUN_RCP_HOST_LINK_TRACE_LEVEL);
	trx_link_init(&link, &ops, NULL, link_sink, NULL, bus_lock_fn, bus_unlock_fn, NULL);

	reset_trx();

	k_thread_create(&link_thread, link_stack, K_THREAD_STACK_SIZEOF(link_stack),
			link_thread_fn, NULL, NULL, NULL,
			CONFIG_WISUN_RCP_HOST_LINK_THREAD_PRIO, 0, K_NO_WAIT);
	k_thread_name_set(&link_thread, "wisun_trx_link");

	/* The RCP refuses requests (INVALID_STATE) until its stack is up; retry RESET for a while */
	for (int i = 0; i < 50; i++) {
		ret = trx_link_reset(&link);
		if (ret == TRXLINK_STATUS_SUCCESS) {
			LOG_INF("RCP link up");
			return 0;
		}
		k_sleep(K_MSEC(100));
	}
	LOG_ERR("RCP did not accept RESET (last status %d)", ret);
	link_stop();
	return -EIO;
}

int trx_link_zephyr_send(const uint8_t *data, size_t len)
{
	return trx_link_send(&link, data, len);
}

void trx_link_zephyr_log_stats(void)
{
	trx_link_log_stats(&link, TRXLOG_ERROR);
}
