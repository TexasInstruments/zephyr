/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc13xx_cc26xx_dma

#include <zephyr/logging/log.h>
#include <errno.h>
#include <driverlib/prcm.h>

#include <driverlib/udma.h>
#include <inc/hw_types.h>
#include <zephyr/irq.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/dma.h>

#ifdef CONFIG_PM
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26X2.h>
#endif

LOG_MODULE_REGISTER(dma_cc13xx_cc26xx, CONFIG_DMA_LOG_LEVEL);

/*
 * Software channels have no peripheral behind them: a transfer is started by a
 * software request and runs in auto mode (the whole block on one request). Their
 * completion is signaled on the combined uDMA done interrupt (INT_DMA_DONE_COMB)
 * once enabled in DONEMASK. They are 0 and 21-24 on cc13x4, 0 and 18-20 on cc13x2.
 */
#ifdef UDMA_CHAN_SW_EVT4
#define DMA_CC13XX_SW_CHANNELS                                                                     \
	(BIT(UDMA_CHAN_SW_EVT0) | BIT(UDMA_CHAN_SW_EVT1) | BIT(UDMA_CHAN_SW_EVT2) |                \
	 BIT(UDMA_CHAN_SW_EVT3) | BIT(UDMA_CHAN_SW_EVT4))
#else
#define DMA_CC13XX_SW_CHANNELS                                                                     \
	(BIT(UDMA_CHAN_SW_EVT0) | BIT(UDMA_CHAN_SW_EVT1) | BIT(UDMA_CHAN_SW_EVT2) |                \
	 BIT(UDMA_CHAN_SW_EVT3))
#endif
#define DMA_CC13XX_IS_SW_CHANNEL(ch) ((DMA_CC13XX_SW_CHANNELS & BIT(ch)) != 0)

struct dma_cc13xx_cc26xx_config {
	uint32_t base;
};

struct dma_cc13xx_cc26xx_data {
	__aligned(1024) tDMAControlTable desc[UDMA_NUM_CHANNELS * 2]; /* primary + alternate */
	struct {
		dma_callback_t cb;
		void *user_data;
		uint8_t data_size;
		bool started;
	} channels[UDMA_NUM_CHANNELS];
	/* Software channel with a transfer in flight: only one at a time */
	uint32_t sw_active;
};

static void dma_cc13xx_cc26xx_isr(const void *arg)
{
	const struct device *dev = arg;
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	uint32_t status = uDMAIntStatus(cfg->base);
	unsigned int key;

	/*
	 * Only clear REQDONE bits for channels this driver owns (i.e. channels
	 * with a registered callback).  Channels whose cb is NULL are owned by
	 * a peripheral driver (e.g. UART0 TX/RX) that clears REQDONE in its
	 * own ISR.  Clearing those bits here races with the peripheral ISR and
	 * can cause it to miss the completion event entirely.
	 */
	uint32_t owned = 0;

	for (int i = 0; i < UDMA_NUM_CHANNELS; i++) {
		if ((status & BIT(i)) && data->channels[i].cb) {
			owned |= BIT(i);
		}
	}
	if (owned) {
		uDMAIntClear(cfg->base, owned);
	}

	/* Before the callbacks: they may start the next software transfer */
	key = irq_lock();
	data->sw_active &= ~owned;
	irq_unlock(key);

	for (int i = 0; i < UDMA_NUM_CHANNELS; i++) {
		if (!(status & BIT(i))) {
			continue;
		}
		if (data->channels[i].cb) {
			data->channels[i].started = false;
			data->channels[i].cb(dev, data->channels[i].user_data, i,
					     DMA_STATUS_COMPLETE);
		}
	}
}

/*
 * uDMA bus error (INT_DMA_ERR). The controller does not record which channel
 * faulted, but it disables that channel before its descriptor reaches Stop mode.
 * Report -EIO to channels with a callback that were stopped that way.
 */
static void dma_cc13xx_cc26xx_err_isr(const void *arg)
{
	const struct device *dev = arg;
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	uint32_t enabled = HWREG(cfg->base + UDMA_O_SETCHANNELEN);
	unsigned int key;

	uDMAErrorStatusClear(cfg->base);
	LOG_ERR("uDMA bus error");

	for (int i = 0; i < UDMA_NUM_CHANNELS; i++) {
		if (!data->channels[i].cb || !data->channels[i].started || (enabled & BIT(i)) ||
		    (data->desc[i].ui32Control & UDMA_MODE_M) == UDMA_MODE_STOP) {
			continue;
		}
		key = irq_lock();
		data->channels[i].started = false;
		data->sw_active &= ~BIT(i);
		irq_unlock(key);
		data->channels[i].cb(dev, data->channels[i].user_data, i, -EIO);
	}
}

static int dma_cc13xx_cc26xx_enable(const struct dma_cc13xx_cc26xx_config *cfg,
				    struct dma_cc13xx_cc26xx_data *data)
{
#ifdef CONFIG_PM
	/* Keeps the PERIPH domain on when other drivers release it */
	Power_setDependency(PowerCC26XX_PERIPH_UDMA);
#else
	PRCMPeripheralRunEnable(PRCM_PERIPH_UDMA);
	PRCMLoadSet();

	/* Wait until PRCM has applied the clock enable to the DMA peripheral */
	while (!PRCMLoadGet()) {
	}
#endif

	uDMAEnable(cfg->base);

	/* Set base address for channel control table (descriptors) */
	uDMAControlBaseSet(cfg->base, data->desc);

	return 0;
}

static int dma_cc13xx_cc26xx_set_addr_adj(uint32_t *control, uint16_t addr_adj,
					  uint32_t addr_inc_flags, uint32_t addr_no_inc_flags,
					  uint32_t inc_mask)
{
	*control = *control & ~inc_mask;
	switch (addr_adj) {
	case DMA_ADDR_ADJ_INCREMENT:
		*control |= addr_inc_flags;
		break;
	case DMA_ADDR_ADJ_NO_CHANGE:
		*control |= addr_no_inc_flags;
		break;
	default:
		LOG_ERR("Invalid DMA address adjustment configuration !");
		return -EINVAL;
	}

	return 0;
}

static int dma_cc13xx_cc26xx_config(const struct device *dev, uint32_t channel,
				    struct dma_config *config)
{
	struct dma_block_config *block = config->head_block;
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	uint32_t src_inc_flags;
	uint32_t dst_inc_flags;
	uint32_t data_size;
	uint32_t control;
	uint32_t xfer_size;
	uint32_t burst_len;
	int rtn;

	if (channel >= UDMA_NUM_CHANNELS) {
		LOG_ERR("Invalid channel %d", channel);
		return -EINVAL;
	}

	if (config->block_count != 1) {
		LOG_ERR("Only single-block transfers are supported (block_count=%d)",
			config->block_count);
		return -ENOTSUP;
	}

	if (config->cyclic || config->source_chaining_en || config->dest_chaining_en) {
		LOG_ERR("Cyclic and chained transfers are not supported");
		return -ENOTSUP;
	}

	switch (config->source_data_size) {
	case 1:
		src_inc_flags = UDMA_SRC_INC_8;
		break;
	case 2:
		src_inc_flags = UDMA_SRC_INC_16;
		break;
	case 4:
		src_inc_flags = UDMA_SRC_INC_32;
		break;
	default:
		LOG_ERR("Invalid source data size");
		return -EINVAL;
	}

	switch (config->dest_data_size) {
	case 1:
		dst_inc_flags = UDMA_DST_INC_8;
		break;
	case 2:
		dst_inc_flags = UDMA_DST_INC_16;
		break;
	case 4:
		dst_inc_flags = UDMA_DST_INC_32;
		break;
	default:
		LOG_ERR("Invalid destination data size");
		return -EINVAL;
	}

	/* The uDMA has one item size for both ends: it cannot convert widths */
	if (config->source_data_size != config->dest_data_size) {
		LOG_ERR("Source and destination data sizes must be equal");
		return -EINVAL;
	}

	data_size = config->source_data_size;
	switch (data_size) {
	case 1:
		control = UDMA_SIZE_8;
		break;
	case 2:
		control = UDMA_SIZE_16;
		break;
	case 4:
		control = UDMA_SIZE_32;
		break;
	default:
		LOG_ERR("Invalid data_size");
		return -EINVAL;
	}

	/* modifies control word according to source_addr_adj */
	rtn = dma_cc13xx_cc26xx_set_addr_adj(&control, block->source_addr_adj, src_inc_flags,
					     UDMA_SRC_INC_NONE, UDMA_SRC_INC_M);
	if (rtn) {
		LOG_ERR("Invalid source address adjustment type");
		return rtn;
	}

	/* modifies control word according to dest_addr_adj */
	rtn = dma_cc13xx_cc26xx_set_addr_adj(&control, block->dest_addr_adj, dst_inc_flags,
					     UDMA_DST_INC_NONE, UDMA_DST_INC_M);
	if (rtn) {
		LOG_ERR("Invalid dest address adjustment type");
		return rtn;
	}

	/* block size in bytes / data size in bytes */
	if (block->block_size % data_size) {
		LOG_ERR("Block size %u is not a multiple of data size %u", block->block_size,
			data_size);
		return -EINVAL;
	}

	xfer_size = block->block_size / data_size;
	if (!xfer_size || xfer_size > UDMA_XFER_SIZE_MAX) {
		LOG_ERR("Invalid block size (must be in range %d to %d)", data_size,
			data_size * UDMA_XFER_SIZE_MAX);
		return -EINVAL;
	}

	burst_len = config->source_burst_length / data_size;
	if (config->source_burst_length != data_size * burst_len) {
		LOG_ERR("Source burst length is not a multiple of data size");
		return -EINVAL;
	} else if (config->source_burst_length != config->dest_burst_length) {
		LOG_ERR("Source and destination burst lengths are not equal");
		return -EINVAL;
	} else if ((burst_len <= UDMA_XFER_SIZE_MAX) && IS_POWER_OF_TWO(burst_len)) {
		/* setting arbitration size in control word */
		control |= LOG2(burst_len) << UDMA_ARB_S;
	} else {
		LOG_ERR("Computed burst length must be a power of 2 between %d and %d)", data_size,
			data_size * UDMA_XFER_SIZE_MAX);
		return -EINVAL;
	}

	/* channel enable status */
	if (uDMAChannelIsEnabled(cfg->base, channel)) {
		LOG_ERR("DMA channel is already occupied");
		return -EBUSY;
	}

	if (DMA_CC13XX_IS_SW_CHANNEL(channel) && !config->dma_callback) {
		LOG_ERR("No callback function provided for software DMA transfer !");
		return -EINVAL;
	}

	/* Save callback before arming the descriptor */
	data->channels[channel].cb = config->dma_callback;
	data->channels[channel].user_data = config->user_data;
	data->channels[channel].data_size = data_size;

	uDMAChannelControlSet(cfg->base, channel | UDMA_PRI_SELECT, control);

	uDMAChannelTransferSet(cfg->base, channel | UDMA_PRI_SELECT,
			       DMA_CC13XX_IS_SW_CHANNEL(channel) ? UDMA_MODE_AUTO : UDMA_MODE_BASIC,
			       (void *)block->source_address, (void *)block->dest_address,
			       xfer_size);

	if (DMA_CC13XX_IS_SW_CHANNEL(channel)) {
		uDMAIntSwEventEnable(cfg->base, channel);
	}

	return 0;
}

static int dma_cc13xx_cc26xx_init(const struct device *dev)
{
	IRQ_CONNECT(DT_INST_IRQ_BY_IDX(0, 0, irq), DT_INST_IRQ_BY_IDX(0, 0, priority),
		    dma_cc13xx_cc26xx_isr, DEVICE_DT_INST_GET(0), 0);
	irq_enable(DT_INST_IRQ_BY_IDX(0, 0, irq));

	IRQ_CONNECT(DT_INST_IRQ_BY_IDX(0, 1, irq), DT_INST_IRQ_BY_IDX(0, 1, priority),
		    dma_cc13xx_cc26xx_err_isr, DEVICE_DT_INST_GET(0), 0);
	irq_enable(DT_INST_IRQ_BY_IDX(0, 1, irq));

	return dma_cc13xx_cc26xx_enable(dev->config, dev->data);
}

static int dma_cc13xx_cc26xx_start(const struct device *dev, uint32_t channel)
{
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	unsigned int key;

	if (channel >= UDMA_NUM_CHANNELS) {
		LOG_ERR("Invalid channel %d", channel);
		return -EINVAL;
	}

	key = irq_lock();

	if (DMA_CC13XX_IS_SW_CHANNEL(channel)) {
		/* Released by the done or error ISR, or by stop() */
		if (data->sw_active & ~BIT(channel)) {
			irq_unlock(key);
			LOG_ERR("Only one software DMA transfer can be performed at a time");
			return -EBUSY;
		}
		data->sw_active |= BIT(channel);
	}

	data->channels[channel].started = true;
	uDMAChannelEnable(cfg->base, channel);

	if (DMA_CC13XX_IS_SW_CHANNEL(channel)) {
		uDMAChannelRequest(cfg->base, channel);
	}

	irq_unlock(key);
	return 0;
}

static int dma_cc13xx_cc26xx_stop(const struct device *dev, uint32_t channel)
{
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	unsigned int key;

	if (channel >= UDMA_NUM_CHANNELS) {
		LOG_ERR("Invalid channel %d", channel);
		return -EINVAL;
	}

	key = irq_lock();
	uDMAChannelDisable(cfg->base, channel);
	data->channels[channel].started = false;
	data->sw_active &= ~BIT(channel);
	irq_unlock(key);

	return 0;
}

static int dma_cc13xx_cc26xx_reload(const struct device *dev, uint32_t channel, uint32_t src,
				    uint32_t dst, size_t size)
{
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	uint32_t xfer_size;

	if (channel >= UDMA_NUM_CHANNELS) {
		return -EINVAL;
	}

	if (data->channels[channel].data_size == 0) {
		LOG_ERR("data_size is zero");
		return -EINVAL;
	}

	if (size % data->channels[channel].data_size) {
		LOG_ERR("Reload size %u is not a multiple of data size %u", size,
			data->channels[channel].data_size);
		return -EINVAL;
	}

	xfer_size = size / data->channels[channel].data_size;

	if (!xfer_size || xfer_size > UDMA_XFER_SIZE_MAX) {
		LOG_ERR("Invalid reload size %u for channel %d", size, channel);
		return -EINVAL;
	}

	if (uDMAChannelIsEnabled(cfg->base, channel)) {
		return -EBUSY;
	}

	uDMAChannelTransferSet(cfg->base, channel | UDMA_PRI_SELECT,
			       DMA_CC13XX_IS_SW_CHANNEL(channel) ? UDMA_MODE_AUTO : UDMA_MODE_BASIC,
			       (void *)src, (void *)dst, xfer_size);

	LOG_DBG("Reloaded channel %d for %08x to %08x (%u bytes)", channel, src, dst, size);

	return 0;
}

static int dma_cc13xx_cc26xx_get_status(const struct device *dev, uint32_t channel,
					struct dma_status *status)
{
	const struct dma_cc13xx_cc26xx_config *cfg = dev->config;
	struct dma_cc13xx_cc26xx_data *data = dev->data;
	uint32_t control;
	uint32_t xfer_remaining;

	if (channel >= UDMA_NUM_CHANNELS) {
		return -EINVAL;
	}

	/*
	 * busy: hardware auto-disables the channel when MODE transitions to
	 * Stop at the end of a transfer, so IsEnabled() == true means active.
	 */
	status->busy = uDMAChannelIsEnabled(cfg->base, channel);

	/*
	 * Read the live control word from the primary descriptor.
	 * The hardware decrements XFERSIZE [13:4] after each item moved and
	 * writes MODE=Stop [2:0] when the transfer finishes.
	 */
	control = data->desc[channel].ui32Control;

	if ((control & UDMA_MODE_M) == UDMA_MODE_STOP) {
		/* Transfer complete (or channel not yet started) */
		status->pending_length = 0;
	} else {
		/* XFERSIZE holds (remaining_items - 1) */
		xfer_remaining = ((control & UDMA_XFER_SIZE_M) >> UDMA_XFER_SIZE_S) + 1;
		status->pending_length = xfer_remaining * data->channels[channel].data_size;
	}

	return 0;
}

static DEVICE_API(dma, dma_cc13xx_cc26xx_api) = {
	.config = dma_cc13xx_cc26xx_config,
	.start = dma_cc13xx_cc26xx_start,
	.stop = dma_cc13xx_cc26xx_stop,
	.reload = dma_cc13xx_cc26xx_reload,
	.get_status = dma_cc13xx_cc26xx_get_status,
};

static const struct dma_cc13xx_cc26xx_config cc13xx_cc26xx_cfg = {
	.base = DT_INST_REG_ADDR(0),
};

static struct dma_cc13xx_cc26xx_data cc13xx_cc26xx_data;

DEVICE_DT_INST_DEFINE(0, &dma_cc13xx_cc26xx_init, NULL, &cc13xx_cc26xx_data, &cc13xx_cc26xx_cfg,
		      PRE_KERNEL_1, CONFIG_DMA_INIT_PRIORITY, &dma_cc13xx_cc26xx_api);
