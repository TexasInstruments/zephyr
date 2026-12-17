/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>

#include "ti_cc14xx.h"

LOG_MODULE_DECLARE(ti_cc14xx, CONFIG_TI_CC14XX_LOG_LEVEL);

/*
 * After CS deasserts the TRX needs this long before CS may assert again,
 * unless it signals ready earlier on INT.
 */
#define TI_CC14XX_READY_DELAY_US 70U

/* Width of the reset pulse at open */
#define TI_CC14XX_RESET_PULSE_US 1000U

/* The controller can report busy for a few bit times after the last frame */
#define TI_CC14XX_RELEASE_TRIES 10

static int ti_cc14xx_transceive(const struct device *dev, const uint8_t *tx, uint8_t tx_len,
				uint8_t *rx, uint8_t len)
{
	const struct ti_cc14xx_config *config = dev->config;
	struct ti_cc14xx_data *data = dev->data;
	struct spi_buf tx_bufs[2];
	const struct spi_buf rx_buf = {
		.buf = rx,
		.len = len,
	};
	struct spi_buf_set tx_set = {
		.buffers = tx_bufs,
		.count = 0,
	};
	const struct spi_buf_set rx_set = {
		.buffers = &rx_buf,
		.count = 1,
	};

	if (tx_len > 0U) {
		tx_bufs[tx_set.count++] = (struct spi_buf){
			.buf = (void *)tx,
			.len = tx_len,
		};
	}
	/* Clock zeros past the request; some controllers would send 0xFF */
	if (len > tx_len) {
		tx_bufs[tx_set.count++] = (struct spi_buf){
			.buf = data->tx_zero,
			.len = len - tx_len,
		};
	}

	return spi_transceive_dt(&config->spi, &tx_set, &rx_set);
}

/* Deassert CS and give the bus to the other devices on it */
static void ti_cc14xx_release_bus(const struct device *dev)
{
	const struct ti_cc14xx_config *config = dev->config;
	int ret = spi_release_dt(&config->spi);

	for (int i = 0; (ret == -EBUSY) && (i < TI_CC14XX_RELEASE_TRIES); i++) {
		k_busy_wait(1);
		ret = spi_release_dt(&config->spi);
	}
	if (ret < 0) {
		/*
		 * The SPI driver gave the bus up on its own: after an error, or after
		 * every transfer with CONFIG_SPI_ASYNC. CS may still be held.
		 */
		LOG_DBG("%s: SPI release returned %d", dev->name, ret);
		(void)gpio_pin_set_dt(&config->spi.config.cs.gpio, 0);
	}
}

void ti_cc14xx_spi_kick_locked(const struct device *dev)
{
	struct ti_cc14xx_data *data = dev->data;
	struct ti_cc14xx_container *tx;
	struct ti_cc14xx_container *rx;
	uint8_t len = 0U;
	int ret;

	if (data->xfer_active || !data->trx_ready || !data->xfer_enabled || data->link_down) {
		return;
	}
	if (sys_slist_is_empty(&data->tx_queue) && !data->int_pending) {
		return;
	}

	rx = ti_cc14xx_pool_alloc(dev);
	if (rx == NULL) {
		/* Retried when the transfer in progress frees its buffers */
		LOG_DBG("%s: no RX buffer", dev->name);
		return;
	}

	tx = ti_cc14xx_next_container_locked(dev);
	if (tx != NULL) {
		len = TI_CC14XX_HDR_LEN + tx->blk.header.host.len + TI_CC14XX_CRC_LEN;
	}
	if (data->int_pending) {
		len = MAX(len, TI_CC14XX_INT_PROBE_LEN);
	}

	data->xfer_tx = tx;
	data->xfer_rx = rx;
	data->xfer_len = len;
	ret = k_work_submit_to_queue(&data->workq, &data->work);
	if (ret < 0) {
		LOG_ERR("%s: transfer start failed (%d)", dev->name, ret);
		if (tx != NULL) {
			sys_slist_prepend(&data->tx_queue, &tx->node);
		}
		(void)ti_cc14xx_pool_free_locked(dev, rx);
		return;
	}

	data->trx_ready = false;
	data->int_pending = false;
	data->xfer_active = true;

	/* The TRX answers the requests in the order they leave the host */
	if (tx != NULL) {
		struct ti_cc14xx_status_map *map;

		SYS_SLIST_FOR_EACH_CONTAINER(&tx->maps, map, node) {
			map->tid = tx->blk.header.host.tid_tx;
		}
		sys_slist_merge_slist(&data->status_queue, &tx->maps);
	}
}

static void ti_cc14xx_xfer_done(const struct device *dev, struct ti_cc14xx_container *tx,
				struct ti_cc14xx_container *rx, bool ok)
{
	struct ti_cc14xx_data *data = dev->data;
	k_spinlock_key_t key;
	bool is_wake;

	key = k_spin_lock(&data->lock);
	/* A block that was on the bus while the link went down is not parsed */
	ok = ok && !data->link_down;
	is_wake = (tx != NULL) && (tx == data->wake_tx);
	if (is_wake) {
		data->wake_tx = NULL;
	}
	if (data->spi_open) {
		data->trx_ready = false;
		k_timer_start(&data->ready_timer, K_USEC(TI_CC14XX_READY_DELAY_US), K_NO_WAIT);
	}
	k_spin_unlock(&data->lock, key);

	ti_cc14xx_on_cs_deassert(dev, tx);

	/*
	 * The transaction stays active until its answers are checked, so the next
	 * block cannot leave before a lost link is known.
	 */
	ti_cc14xx_rx_process(dev, tx, rx, ok);

	key = k_spin_lock(&data->lock);
	data->xfer_active = false;
	if (is_wake) {
		/* The wake worked only if the block it brought back kept the link up */
		data->wake_ok = ok && !data->link_down;
		data->wake_wait = false;
	}
	(void)ti_cc14xx_pool_free_locked(dev, rx);
	ti_cc14xx_spi_kick_locked(dev);
	k_spin_unlock(&data->lock, key);

	/* Buffers and status maps were freed: send the stream fragments that waited */
	if (atomic_get(&data->stream_pending) != 0) {
		(void)k_work_submit_to_queue(&data->workq, &data->stream_work);
	}
}

/*
 * One transaction in one CS cycle. The SPI driver keeps CS asserted and the
 * bus locked between the two reads, so the rest of a block that is longer
 * than the first read follows without another device on the bus.
 */
static void ti_cc14xx_xfer_work(struct k_work *work)
{
	struct ti_cc14xx_data *data = CONTAINER_OF(work, struct ti_cc14xx_data, work);
	const struct device *dev = data->dev;
	struct ti_cc14xx_container *tx = data->xfer_tx;
	struct ti_cc14xx_container *rx = data->xfer_rx;
	uint8_t first = data->xfer_len;
	uint8_t tx_len = 0U;
	k_spinlock_key_t key;
	bool ok = false;
	bool down;
	int ret;

	/* The link may have gone down after this transfer was queued: send nothing */
	key = k_spin_lock(&data->lock);
	down = data->link_down;
	k_spin_unlock(&data->lock, key);
	if (down) {
		ti_cc14xx_xfer_done(dev, tx, rx, false);
		return;
	}

	if (tx != NULL) {
		tx_len = TI_CC14XX_HDR_LEN + tx->blk.header.host.len + TI_CC14XX_CRC_LEN;
	}

	ret = ti_cc14xx_transceive(dev, (tx != NULL) ? tx->blk.raw : NULL, tx_len, rx->blk.raw,
				   first);
	if (ret == 0) {
		uint8_t rx_tlen = rx->blk.header.trx.len;
		uint16_t total = TI_CC14XX_HDR_LEN + rx_tlen + TI_CC14XX_CRC_LEN;

		if (rx_tlen > TI_CC14XX_MAX_TLEN) {
			LOG_ERR("%s: block length %u (%d)", dev->name, rx_tlen, -EIO);
		} else if (total > first) {
			ret = ti_cc14xx_transceive(dev, NULL, 0U, &rx->blk.raw[first],
						   total - first);
			ok = (ret == 0);
		} else {
			ok = true;
		}
	}
	ti_cc14xx_release_bus(dev);

	if (ret < 0) {
		LOG_ERR("%s: SPI transfer failed (%d)", dev->name, ret);
	}
	ti_cc14xx_xfer_done(dev, tx, rx, ok);
}

static void ti_cc14xx_ready_timeout(struct k_timer *timer)
{
	struct ti_cc14xx_data *data = CONTAINER_OF(timer, struct ti_cc14xx_data, ready_timer);
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	/* The kick waits for a transaction whose answers are still being checked */
	if (!data->trx_ready) {
		data->trx_ready = true;
		ti_cc14xx_spi_kick_locked(data->dev);
	}
	k_spin_unlock(&data->lock, key);
}

static void ti_cc14xx_int_handler(const struct device *port, struct gpio_callback *cb,
				  uint32_t pins)
{
	struct ti_cc14xx_data *data = CONTAINER_OF(cb, struct ti_cc14xx_data, int_cb);
	k_spinlock_key_t key;

	ARG_UNUSED(port);
	ARG_UNUSED(pins);

	key = k_spin_lock(&data->lock);
	/* Read on the next transaction, also when INT asserts during this one */
	data->int_pending = true;
	if (!data->xfer_active) {
		k_timer_stop(&data->ready_timer);
		data->trx_ready = true;
		ti_cc14xx_spi_kick_locked(data->dev);
	}
	k_spin_unlock(&data->lock, key);
}

int ti_cc14xx_spi_open(const struct device *dev)
{
	const struct ti_cc14xx_config *config = dev->config;
	struct ti_cc14xx_data *data = dev->data;
	k_timepoint_t end;
	k_spinlock_key_t key;
	bool ready;
	int ret;

	key = k_spin_lock(&data->lock);
	data->xfer_active = false;
	data->int_pending = false;
	data->trx_ready = false;
	data->spi_open = true;
	data->xfer_enabled = true;
	k_spin_unlock(&data->lock, key);

	ret = gpio_pin_interrupt_configure_dt(&config->int_gpio, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("%s: INT interrupt setup failed (%d)", dev->name, ret);
		goto fail;
	}

	ret = gpio_pin_set_dt(&config->reset_gpio, 1);
	if (ret < 0) {
		LOG_ERR("%s: reset assert failed (%d)", dev->name, ret);
		goto fail;
	}
	k_busy_wait(TI_CC14XX_RESET_PULSE_US);
	ret = gpio_pin_set_dt(&config->reset_gpio, 0);
	if (ret < 0) {
		LOG_ERR("%s: reset release failed (%d)", dev->name, ret);
		goto fail;
	}

	end = sys_timepoint_calc(K_MSEC(CONFIG_TI_CC14XX_TIMEOUT_MS));
	k_timer_start(&data->ready_timer, K_USEC(TI_CC14XX_READY_DELAY_US), K_NO_WAIT);
	for (;;) {
		/* The ready timer and the INT handler write the flag under the lock */
		key = k_spin_lock(&data->lock);
		ready = data->trx_ready;
		k_spin_unlock(&data->lock, key);
		if (ready) {
			break;
		}
		if (sys_timepoint_expired(end)) {
			ret = -ETIMEDOUT;
			LOG_ERR("%s: TRX not ready after reset (%d)", dev->name, ret);
			goto fail;
		}
		k_sleep(K_TICKS(1));
	}
	k_msleep(TI_CC14XX_BOOT_DELAY_MS);

	return 0;

fail:
	ti_cc14xx_spi_close(dev);
	return ret;
}

void ti_cc14xx_spi_close(const struct device *dev)
{
	const struct ti_cc14xx_config *config = dev->config;
	struct ti_cc14xx_data *data = dev->data;
	struct k_work_sync sync;
	k_spinlock_key_t key;

	key = k_spin_lock(&data->lock);
	data->xfer_enabled = false;
	k_spin_unlock(&data->lock, key);

	/* Stream sending queues transfers, so it stops first; a transaction then ends */
	(void)k_work_cancel_sync(&data->stream_work, &sync);
	(void)k_work_flush(&data->work, &sync);
	(void)k_work_cancel_delayable_sync(&data->lost_work, &sync);

	(void)gpio_pin_interrupt_configure_dt(&config->int_gpio, GPIO_INT_DISABLE);
	k_timer_stop(&data->ready_timer);

	key = k_spin_lock(&data->lock);
	data->spi_open = false;
	data->trx_ready = false;
	data->int_pending = false;
	k_spin_unlock(&data->lock, key);
}

int ti_cc14xx_spi_init(const struct device *dev)
{
	const struct ti_cc14xx_config *config = dev->config;
	struct ti_cc14xx_data *data = dev->data;
	const struct k_work_queue_config wq_cfg = {
		.name = dev->name,
	};
	int ret;

	if (!spi_is_ready_dt(&config->spi)) {
		LOG_ERR("%s: SPI bus not ready", dev->name);
		return -ENODEV;
	}
	if (!gpio_is_ready_dt(&config->reset_gpio) || !gpio_is_ready_dt(&config->int_gpio)) {
		LOG_ERR("%s: GPIO not ready", dev->name);
		return -ENODEV;
	}

	/* Open resets the TRX, so leave it running until then */
	ret = gpio_pin_configure_dt(&config->reset_gpio, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("%s: reset setup failed (%d)", dev->name, ret);
		return ret;
	}

	ret = gpio_pin_configure_dt(&config->int_gpio, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("%s: INT setup failed (%d)", dev->name, ret);
		return ret;
	}

	k_timer_init(&data->ready_timer, ti_cc14xx_ready_timeout, NULL);
	k_work_init(&data->work, ti_cc14xx_xfer_work);
	k_work_queue_init(&data->workq);
	k_work_queue_start(&data->workq, config->stack, config->stack_size,
			   CONFIG_TI_CC14XX_SPI_THREAD_PRIORITY, &wq_cfg);

	/* The interrupt itself is enabled at open */
	gpio_init_callback(&data->int_cb, ti_cc14xx_int_handler, BIT(config->int_gpio.pin));
	ret = gpio_add_callback_dt(&config->int_gpio, &data->int_cb);
	if (ret < 0) {
		LOG_ERR("%s: INT callback setup failed (%d)", dev->name, ret);
		return ret;
	}

	return 0;
}
