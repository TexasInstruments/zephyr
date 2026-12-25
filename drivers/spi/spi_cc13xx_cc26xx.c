/*
 * Copyright (c) 2019 Brett Witherspoon
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc13xx_cc26xx_spi

#define LOG_LEVEL CONFIG_SPI_LOG_LEVEL
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(spi_cc13xx_cc26xx);

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi/rtio.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/dt-bindings/pinctrl/cc13xx_cc26xx-pinctrl.h>
#include <zephyr/irq.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/policy.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include <driverlib/prcm.h>
#include <inc/hw_memmap.h>

/*
 * CC13x4 / CC26x4 driverlib has the SPI IP (peripheral mode, LSB first, DMA). CC13x2 / CC26x2
 * driverlib has the older SSI IP (controller only, MSB first). Map the common code onto the
 * interface that the SoC series provides.
 */
#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
#include <driverlib/spi.h>
#include <inc/hw_spi.h>

/* driverlib GPIO is used for the CPOL=1 SCK pre-stage fix */
#include <driverlib/gpio.h>

#define SPI_CC13XX_CC26XX_IS_X4 1

#define SPI_HW_BASE0             SPI0_BASE
#define SPI_HW_BASE1             SPI1_BASE
#define SPI_HW_DISABLE(base)     SPIDisable(base)
#define SPI_HW_ENABLE(base)      SPIEnable(base)
#define SPI_HW_BUSY(base)        SPIBusy(base)
#define SPI_HW_DATA_PUT(base, d) SPIDataPut(base, d)
#define SPI_HW_DATA_GET(base, d) SPIDataGet(base, d)
#else
#include <driverlib/ssi.h>

#define SPI_CC13XX_CC26XX_IS_X4 0

#define SPI_HW_BASE0             SSI0_BASE
#define SPI_HW_BASE1             SSI1_BASE
#define SPI_HW_DISABLE(base)     SSIDisable(base)
#define SPI_HW_ENABLE(base)      SSIEnable(base)
#define SPI_HW_BUSY(base)        SSIBusy(base)
#define SPI_HW_DATA_PUT(base, d) SSIDataPut(base, d)
#define SPI_HW_DATA_GET(base, d) SSIDataGet(base, d)
#endif

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
#include <zephyr/drivers/dma.h>

#include <driverlib/udma.h>
#include <inc/hw_udma.h>
#endif /* CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN */

#ifdef CONFIG_PM
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26X2.h>
#endif

#include "spi_context.h"

#define SPI_CC13XX_CC26XX_DFS 1 /* only 8-bit frames are supported */

/* Peripheral mode exists on CC13x4 / CC26x4 only */
#define SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(op)                                                      \
	(SPI_CC13XX_CC26XX_IS_X4 && IS_ENABLED(CONFIG_SPI_SLAVE) &&                                \
	 (SPI_OP_MODE_GET(op) == SPI_OP_MODE_SLAVE))

#define SPI_CC13X4_26X4_DUMMY_DATA 0x00

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
#define SPI_CC13XX_CC26XX_INT_MASK (SPI_DMA_DONE_RX | SPI_DMA_DONE_TX | SPI_RXFIFO_OVF)

#define SPI_CC13XX_CC26XX_DMA_RX_DONE BIT(0)
#define SPI_CC13XX_CC26XX_DMA_TX_DONE BIT(1)

#define SPI_CC13XX_CC26XX_MAX_DMA_XFER UDMA_XFER_SIZE_MAX

#define SPI_CC13XX_CC26XX_DMA_BURST_LEN 4
#endif /* CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN */

struct spi_cc13xx_cc26xx_config {
	uint32_t base;
	uint32_t prcm_periph;
	uint32_t prcm_domain;
#ifdef CONFIG_PM
	uint16_t power_res_id;
#endif
	const struct pinctrl_dev_config *pcfg;
#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
	const struct device *gpio_dev;
#endif
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	void (*irq_config_func)(void);
	/* NULL when the instance has no "dmas" property: polled transfers are used */
	const struct device *dma_dev;
	uint8_t dma_channel_tx;
	uint8_t dma_channel_rx;
#endif
};

struct spi_cc13xx_cc26xx_data {
	struct spi_context ctx;
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	struct dma_block_config block_cfg_tx;
	struct dma_config dma_cfg_tx;
	struct dma_block_config block_cfg_rx;
	struct dma_config dma_cfg_rx;
	volatile uint32_t dma_tx_xfer_len;
	volatile uint32_t dma_rx_xfer_len;
	volatile uint8_t dma_status_flags;
	/*
	 * Peripheral: frames the TX / RX channel has covered so far, and the frames the controller
	 * will clock (the longer of the TX and RX totals). Each direction is kept running on the
	 * dummy buffers until both have covered the whole transfer.
	 */
	uint32_t dma_tx_frames;
	uint32_t dma_rx_frames;
	uint32_t dma_total_frames;
	/* Standby lock taken for the current transfer and not yet released */
	bool xfer_pm_held;
#endif
#if defined(CONFIG_PM) && defined(CONFIG_SPI_SLAVE)
	bool slave_pm_lock_held;
#endif
};

#define CPU_FREQ DT_PROP(DT_PATH(cpus, cpu_0), clock_frequency)

/* During a transfer: no standby, and system PM must not suspend the SPI */
static void spi_cc13xx_cc26xx_xfer_pm_get(const struct device *dev)
{
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	struct spi_cc13xx_cc26xx_data *data = dev->data;

	data->xfer_pm_held = true;
#endif
	pm_device_busy_set(dev);
	pm_policy_state_lock_get(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
}

/* Called from the ISR and from the abort path: only the first caller releases */
static void spi_cc13xx_cc26xx_xfer_pm_put(const struct device *dev)
{
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	struct spi_cc13xx_cc26xx_data *data = dev->data;

	if (!data->xfer_pm_held) {
		return;
	}
	data->xfer_pm_held = false;
#endif
	pm_policy_state_lock_put(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
	pm_device_busy_clear(dev);
}

/* Peripheral: stay out of standby until release() */
static void spi_cc13xx_cc26xx_slave_pm_lock_get(struct spi_cc13xx_cc26xx_data *data,
						const struct spi_config *config)
{
#if defined(CONFIG_PM) && defined(CONFIG_SPI_SLAVE)
	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation) && !data->slave_pm_lock_held) {
		pm_policy_state_lock_get(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
		data->slave_pm_lock_held = true;
	}
#endif
}

static void spi_cc13xx_cc26xx_slave_pm_lock_put(struct spi_cc13xx_cc26xx_data *data)
{
#if defined(CONFIG_PM) && defined(CONFIG_SPI_SLAVE)
	if (data->slave_pm_lock_held) {
		pm_policy_state_lock_put(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
		data->slave_pm_lock_held = false;
	}
#else
	ARG_UNUSED(data);
#endif
}

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
/* TX source when there is no TX buffer, RX sink when there is no RX buffer */
static uint8_t dummy_tx_data = SPI_CC13X4_26X4_DUMMY_DATA;
static uint8_t dummy_rx_data;
#endif

#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
static const pinctrl_soc_pin_t *spi_cc13xx_cc26xx_find_fss_pin(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	const struct pinctrl_state *state = NULL;

	for (uint8_t s = 0; s < cfg->pcfg->state_cnt; s++) {
		if (cfg->pcfg->states[s].id == PINCTRL_STATE_DEFAULT) {
			state = &cfg->pcfg->states[s];
			break;
		}
	}

	if (state == NULL) {
		return NULL;
	}

	for (uint8_t p = 0; p < state->pin_cnt; p++) {
		uint32_t fn = state->pins[p].iofunc;

		if (fn == IOC_PORT_MCU_SSI0_FSS || fn == IOC_PORT_MCU_SSI1_FSS
#ifdef IOC_PORT_MCU_SPI2_FSS
		    || fn == IOC_PORT_MCU_SPI2_FSS
#endif
#ifdef IOC_PORT_MCU_SPI3_FSS
		    || fn == IOC_PORT_MCU_SPI3_FSS
#endif
		) {
			return &state->pins[p];
		}
	}

	return NULL;
}
#endif /* CONFIG_SOC_SERIES_CC13X4_CC26X4 */

static int spi_cc13xx_cc26xx_configure(const struct device *dev,
				       const struct spi_config *config)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	uint32_t prot;
#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
	uint32_t spi_op_mode;
	uint32_t frequency;
	const pinctrl_soc_pin_t *fss;
#endif
	int ret;

	if (spi_context_configured(ctx, config)) {
		/* release() dropped the lock */
		spi_cc13xx_cc26xx_slave_pm_lock_get(data, config);
		return 0;
	}

	if (config->operation & SPI_HALF_DUPLEX) {
		LOG_ERR("Half-duplex not supported");
		return -ENOTSUP;
	}

#ifndef CONFIG_SOC_SERIES_CC13X4_CC26X4
	/* Slave mode has not been implemented */
	if (SPI_OP_MODE_GET(config->operation) != SPI_OP_MODE_MASTER) {
		LOG_ERR("Slave mode is not supported");
		return -ENOTSUP;
	}
#endif

	/* Word sizes other than 8 bits has not been implemented */
	if (SPI_WORD_SIZE_GET(config->operation) != 8) {
		LOG_ERR("Word sizes other than 8 bits are not supported");
		return -ENOTSUP;
	}

#ifndef CONFIG_SOC_SERIES_CC13X4_CC26X4
	if (config->operation & SPI_TRANSFER_LSB) {
		LOG_ERR("Transfer LSB first mode is not supported");
		return -EINVAL;
	}
#endif

	if (IS_ENABLED(CONFIG_SPI_EXTENDED_MODES) &&
	    (config->operation & SPI_LINES_MASK) != SPI_LINES_SINGLE) {
		LOG_ERR("Multiple lines are not supported");
		return -EINVAL;
	}

	if (config->operation & SPI_CS_ACTIVE_HIGH && !spi_cs_is_gpio(config)) {
		LOG_ERR("Active high CS requires emulation through a GPIO line.");
		return -EINVAL;
	}

#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation)) {
		spi_op_mode = SPI_MODE_PERIPHERAL;
		/* Peripheral: SCK must be <= CPU_FREQ/12 (driverlib ASSERT is compiled out) */
		if (config->frequency > CPU_FREQ / 12) {
			LOG_ERR("Peripheral SCK %u Hz exceeds max %u Hz (CPU_FREQ/12 = %u)",
				(unsigned int)config->frequency, (unsigned int)(CPU_FREQ / 12),
				(unsigned int)(CPU_FREQ / 12));
			return -ENOTSUP;
		}
		frequency = CPU_FREQ;
	} else {
		spi_op_mode = SPI_MODE_CONTROLLER;
		frequency = config->frequency;

		if (frequency < 200000) {
			LOG_ERR("Frequencies lower than 200 kHz are not supported");
			return -EINVAL;
		}

		if (2 * frequency > CPU_FREQ) {
			LOG_ERR("Frequency greater than supported in controller mode");
			return -EINVAL;
		}
	}

	/* 4-wire (HW CS) for peripheral or no GPIO CS, else 3-wire */
	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation) || !spi_cs_is_gpio(config)) {
		if (SPI_MODE_GET(config->operation) & SPI_MODE_CPOL) {
			prot = (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA)
				       ? SPI_FRF_MOTO_MODE_7
				       : SPI_FRF_MOTO_MODE_6;
		} else {
			prot = (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA)
				       ? SPI_FRF_MOTO_MODE_5
				       : SPI_FRF_MOTO_MODE_4;
		}
	} else {
		if (SPI_MODE_GET(config->operation) & SPI_MODE_CPOL) {
			prot = (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA)
				       ? SPI_FRF_MOTO_MODE_3
				       : SPI_FRF_MOTO_MODE_2;
		} else {
			prot = (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA)
				       ? SPI_FRF_MOTO_MODE_1
				       : SPI_FRF_MOTO_MODE_0;
		}
	}
#else
	if (config->frequency < CPU_FREQ / (254 * (255 + 1))) {
		LOG_ERR("Frequencies lower than %d Hz are not supported",
			CPU_FREQ / (254 * (255 + 1)));
		return -EINVAL;
	}

	if (2 * config->frequency > CPU_FREQ) {
		LOG_ERR("Frequency greater than supported in master mode");
		return -EINVAL;
	}

	if (SPI_MODE_GET(config->operation) & SPI_MODE_CPOL) {
		if (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA) {
			prot = SSI_FRF_MOTO_MODE_3;
		} else {
			prot = SSI_FRF_MOTO_MODE_2;
		}
	} else {
		if (SPI_MODE_GET(config->operation) & SPI_MODE_CPHA) {
			prot = SSI_FRF_MOTO_MODE_1;
		} else {
			prot = SSI_FRF_MOTO_MODE_0;
		}
	}
#endif /* CONFIG_SOC_SERIES_CC13X4_CC26X4 */

	/* A peripheral instance may be reconfigured as controller: drop its standby lock */
	if (!SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation)) {
		spi_cc13xx_cc26xx_slave_pm_lock_put(data);
	}

#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
	/* DIOs reset LOW: drive a controller FSS high before pinctrl so CS is not asserted */
	fss = spi_cc13xx_cc26xx_find_fss_pin(dev);
	if (fss != NULL) {
		ret = gpio_pin_configure(cfg->gpio_dev, fss->pin,
					 SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation)
						 ? GPIO_INPUT
						 : (GPIO_OUTPUT | GPIO_OUTPUT_INIT_HIGH));
		if (ret < 0) {
			LOG_ERR("Configuring FSS pin failed: %d", ret);
			return ret;
		}
	}
#endif

	ret = pinctrl_apply_state(cfg->pcfg, PINCTRL_STATE_DEFAULT);
	if (ret < 0) {
		LOG_ERR("applying SPI pinctrl state failed");
		return ret;
	}

	ctx->config = config;

	/* Disable SSI before making configuration changes */
	SPI_HW_DISABLE(cfg->base);

	/* Configure SSI */
#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
	SPIConfigSetExpClk(cfg->base, CPU_FREQ, prot, spi_op_mode, frequency, 8);

	if (SPI_MODE_GET(config->operation) & SPI_MODE_LOOP) {
		HWREG(cfg->base + SPI_O_CTL1) |= SPI_CTL1_LBM;
	} else {
		HWREG(cfg->base + SPI_O_CTL1) &= ~SPI_CTL1_LBM;
	}

	if (config->operation & SPI_TRANSFER_LSB) {
		HWREG(cfg->base + SPI_O_CTL1) &= ~SPI_CTL1_MSB_ENABLE;
	} else {
		HWREG(cfg->base + SPI_O_CTL1) |= SPI_CTL1_MSB_ENABLE;
	}
#else
	SSIConfigSetExpClk(cfg->base, CPU_FREQ, prot,
			   SSI_MODE_MASTER, config->frequency, 8);

	if (SPI_MODE_GET(config->operation) & SPI_MODE_LOOP) {
		sys_set_bit(cfg->base + SSI_O_CR1, 0);
	}
#endif

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	/* Low TX threshold so the uDMA keeps ahead at high SCK (UDMA_01) */
	HWREG(cfg->base + SPI_O_IFLS) = SPI_IFLS_TXIFLSEL_LVL_1_2 | SPI_IFLS_RXIFLSEL_LVL_1_2;
#endif

	/* Re-enable SSI after making configuration changes */
	SPI_HW_ENABLE(cfg->base);

	LOG_DBG("Configured: %s, %u Hz, mode %u, %s first, loopback %d",
		SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation) ? "peripheral" : "controller",
		(unsigned int)config->frequency,
		(unsigned int)(SPI_MODE_GET(config->operation) & (SPI_MODE_CPOL | SPI_MODE_CPHA)),
		(config->operation & SPI_TRANSFER_LSB) ? "LSB" : "MSB",
		!!(SPI_MODE_GET(config->operation) & SPI_MODE_LOOP));

	spi_cc13xx_cc26xx_slave_pm_lock_get(data, config);

	return 0;
}

static int spi_cc13xx_cc26xx_transceive_poll(const struct device *dev,
					     const struct spi_config *config,
					     const struct spi_buf_set *tx_bufs,
					     const struct spi_buf_set *rx_bufs)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	uint32_t txd, rxd;
	int err;

	/* Polled peripheral would block forever waiting for SCK */
	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation)) {
		LOG_ERR("Peripheral mode requires DMA (SPI_CC13XX_CC26XX_DMA_DRIVEN and dmas)");
		return -ENOTSUP;
	}

	spi_context_lock(ctx, false, NULL, NULL, config);
	spi_cc13xx_cc26xx_xfer_pm_get(dev);

	err = spi_cc13xx_cc26xx_configure(dev, config);
	if (err) {
		goto done;
	}

	spi_context_buffers_setup(ctx, tx_bufs, rx_bufs, 1);

	spi_context_cs_control(ctx, true);

	/* Check first: empty buffer sets must not clock a dummy frame */
	while (spi_context_tx_on(ctx) || spi_context_rx_on(ctx)) {
		if (spi_context_tx_buf_on(ctx)) {
			txd = *ctx->tx_buf;
		} else {
			txd = 0U;
		}

		SPI_HW_DATA_PUT(cfg->base, txd);

		spi_context_update_tx(ctx, 1, 1);

		SPI_HW_DATA_GET(cfg->base, &rxd);

		if (spi_context_rx_buf_on(ctx)) {
			*ctx->rx_buf = rxd;
		}

		spi_context_update_rx(ctx, 1, 1);
	}

	spi_context_cs_control(ctx, false);

done:
	spi_cc13xx_cc26xx_xfer_pm_put(dev);
	spi_context_release(ctx, err);
	return err;
}

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
/* FIFORST only works while the SPI is disabled */
static void spi_cc13xx_cc26xx_reset_txrx_fifos(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;

	SPI_HW_DISABLE(cfg->base);
	HWREG(cfg->base + SPI_O_CTL1) |= SPI_CTL1_FIFORST;
	k_busy_wait(1);
	HWREG(cfg->base + SPI_O_CTL1) &= ~SPI_CTL1_FIFORST;
	SPI_HW_ENABLE(cfg->base);
}

/* DMA done is latched in UDMA:REQDONE, not cleared by SPI:ICLR */
static inline void spi_cc13xx_cc26xx_dma_done_clear(uint8_t dma_channel)
{
	sys_write32(BIT(dma_channel), UDMA0_BASE + UDMA_O_REQDONE);
}

static void spi_cc13xx_cc26xx_dma_xfer_config(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;

	data->block_cfg_tx.dest_address = cfg->base + SPI_O_TXDATA;
	data->block_cfg_tx.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	data->dma_cfg_tx.dma_slot = 0;
	data->dma_cfg_tx.channel_direction = MEMORY_TO_PERIPHERAL;
	data->dma_cfg_tx.block_count = 1;
	data->dma_cfg_tx.head_block = &data->block_cfg_tx;
	data->dma_cfg_tx.source_data_size = SPI_CC13XX_CC26XX_DFS;
	data->dma_cfg_tx.dest_data_size = SPI_CC13XX_CC26XX_DFS;
	data->dma_cfg_tx.source_burst_length = SPI_CC13XX_CC26XX_DMA_BURST_LEN;
	data->dma_cfg_tx.dest_burst_length = SPI_CC13XX_CC26XX_DMA_BURST_LEN;
	data->dma_cfg_tx.dma_callback = NULL;
	data->dma_cfg_tx.user_data = NULL;

	data->block_cfg_rx.source_address = cfg->base + SPI_O_RXDATA;
	data->block_cfg_rx.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	data->dma_cfg_rx.dma_slot = 0;
	data->dma_cfg_rx.channel_direction = PERIPHERAL_TO_MEMORY;
	data->dma_cfg_rx.block_count = 1;
	data->dma_cfg_rx.head_block = &data->block_cfg_rx;
	data->dma_cfg_rx.source_data_size = SPI_CC13XX_CC26XX_DFS;
	data->dma_cfg_rx.dest_data_size = SPI_CC13XX_CC26XX_DFS;
	data->dma_cfg_rx.source_burst_length = SPI_CC13XX_CC26XX_DMA_BURST_LEN;
	data->dma_cfg_rx.dest_burst_length = SPI_CC13XX_CC26XX_DMA_BURST_LEN;
	data->dma_cfg_rx.dma_callback = NULL;
	data->dma_cfg_rx.user_data = NULL;
}

static int spi_cc13xx_cc26xx_dma_load_tx(const struct device *dev, size_t len)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	int ret;

	if (spi_context_tx_buf_on(ctx)) {
		data->block_cfg_tx.source_address = (uint32_t)ctx->tx_buf;
		data->block_cfg_tx.source_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	} else {
		data->block_cfg_tx.source_address = (uint32_t)&dummy_tx_data;
		data->block_cfg_tx.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	}
	data->block_cfg_tx.block_size = len * SPI_CC13XX_CC26XX_DFS;

	LOG_DBG("DMA TX ch%u config: %s 0x%08x -> TXDATA 0x%08x, %u byte(s)", cfg->dma_channel_tx,
		spi_context_tx_buf_on(ctx) ? "buf" : "dummy", data->block_cfg_tx.source_address,
		data->block_cfg_tx.dest_address, data->block_cfg_tx.block_size);

	ret = dma_config(cfg->dma_dev, cfg->dma_channel_tx, &data->dma_cfg_tx);
	if (ret) {
		LOG_ERR("dma_config() failed for TX ch%u: %d", cfg->dma_channel_tx, ret);
	}

	return ret;
}

static int spi_cc13xx_cc26xx_dma_load_rx(const struct device *dev, size_t len)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	int ret;

	if (spi_context_rx_buf_on(ctx)) {
		data->block_cfg_rx.dest_address = (uint32_t)ctx->rx_buf;
		data->block_cfg_rx.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	} else {
		data->block_cfg_rx.dest_address = (uint32_t)&dummy_rx_data;
		data->block_cfg_rx.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	}
	data->block_cfg_rx.block_size = len * SPI_CC13XX_CC26XX_DFS;

	LOG_DBG("DMA RX ch%u config: RXDATA 0x%08x -> %s 0x%08x, %u byte(s)", cfg->dma_channel_rx,
		data->block_cfg_rx.source_address, spi_context_rx_buf_on(ctx) ? "buf" : "dummy",
		data->block_cfg_rx.dest_address, data->block_cfg_rx.block_size);

	ret = dma_config(cfg->dma_dev, cfg->dma_channel_rx, &data->dma_cfg_rx);
	if (ret) {
		LOG_ERR("dma_config() failed for RX ch%u: %d", cfg->dma_channel_rx, ret);
	}

	return ret;
}

static void spi_cc13xx_cc26xx_dma_halt(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;

	SPIDMADisable(cfg->base, SPI_DMA_TX | SPI_DMA_RX);
	dma_stop(cfg->dma_dev, cfg->dma_channel_tx);
	dma_stop(cfg->dma_dev, cfg->dma_channel_rx);

	SPIIntDisable(cfg->base, SPI_CC13XX_CC26XX_INT_MASK);
	spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_tx);
	spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_rx);
	SPIIntClear(cfg->base, SPI_CC13XX_CC26XX_INT_MASK);
}

/* Clear stale events before arming, else an old TX done fires */
static int spi_cc13xx_cc26xx_dma_start(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	int ret;

	SPIDMADisable(cfg->base, SPI_DMA_TX);
	spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_tx);
	SPIIntClear(cfg->base, SPI_DMA_DONE_TX);
	SPIIntEnable(cfg->base, SPI_DMA_DONE_TX);

	ret = dma_start(cfg->dma_dev, cfg->dma_channel_tx);
	if (ret) {
		LOG_ERR("dma_start() failed for TX ch%u: %d", cfg->dma_channel_tx, ret);
		return ret;
	}

	SPIDMADisable(cfg->base, SPI_DMA_RX);
	spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_rx);
	SPIIntClear(cfg->base, SPI_DMA_DONE_RX | SPI_RXFIFO_OVF);
	SPIIntEnable(cfg->base, SPI_DMA_DONE_RX | SPI_RXFIFO_OVF);

	ret = dma_start(cfg->dma_dev, cfg->dma_channel_rx);
	if (ret) {
		LOG_ERR("dma_start() failed for RX ch%u: %d", cfg->dma_channel_rx, ret);
		return ret;
	}

	/* Enable RX trigger first so it drains the FIFO */
	SPIDMAEnable(cfg->base, SPI_DMA_RX);
	SPIDMAEnable(cfg->base, SPI_DMA_TX);

	LOG_DBG("DMA started: TX ch%u + RX ch%u armed, SPI DMACR=0x%x IMASK=0x%x",
		cfg->dma_channel_tx, cfg->dma_channel_rx,
		(unsigned int)HWREG(cfg->base + SPI_O_DMACR),
		(unsigned int)HWREG(cfg->base + SPI_O_IMASK));

	return 0;
}

/* Returns 0 if a chunk was started, 1 if done, <0 on error */
static int spi_cc13xx_cc26xx_dma_prime(const struct device *dev)
{
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	size_t tx_len = MIN(data->ctx.tx_len, SPI_CC13XX_CC26XX_MAX_DMA_XFER);
	size_t rx_len = MIN(data->ctx.rx_len, SPI_CC13XX_CC26XX_MAX_DMA_XFER);
	size_t load_tx_len, load_rx_len;
	int ret;

	if (tx_len == 0 && rx_len == 0) {
		LOG_DBG("No data left, transaction complete");
		return 1;
	}

	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(data->ctx.config->operation)) {
		/*
		 * Peripheral: arm each channel for its full length, no mid-transfer re-arm. A
		 * direction without application data runs on the dummy buffers for the whole
		 * transfer, so it never has to be re-armed while the other one is still clocking.
		 */
		load_tx_len = tx_len ? tx_len
				     : MIN(data->dma_total_frames - data->dma_tx_frames,
					   SPI_CC13XX_CC26XX_MAX_DMA_XFER);
		load_rx_len = rx_len ? rx_len
				     : MIN(data->dma_total_frames - data->dma_rx_frames,
					   SPI_CC13XX_CC26XX_MAX_DMA_XFER);
	} else {
		if (tx_len == 0) {
			load_tx_len = rx_len;
			load_rx_len = rx_len;
		} else if (rx_len == 0) {
			load_tx_len = tx_len;
			load_rx_len = tx_len;
		} else {
			load_tx_len = MIN(tx_len, rx_len);
			load_rx_len = load_tx_len;
		}
	}

	LOG_DBG("Next chunk: tx %u / rx %u frame(s) (ctx tx_len %u, rx_len %u)", load_tx_len,
		load_rx_len, data->ctx.tx_len, data->ctx.rx_len);

	data->dma_tx_xfer_len = load_tx_len;
	data->dma_rx_xfer_len = load_rx_len;
	data->dma_status_flags = 0;

	/* dma_config() refuses a channel that is still enabled */
	spi_cc13xx_cc26xx_dma_halt(dev);

	ret = spi_cc13xx_cc26xx_dma_load_tx(dev, load_tx_len);
	if (ret) {
		return ret;
	}

	ret = spi_cc13xx_cc26xx_dma_load_rx(dev, load_rx_len);
	if (ret) {
		return ret;
	}

	ret = spi_cc13xx_cc26xx_dma_start(dev);
	if (ret) {
		spi_cc13xx_cc26xx_dma_halt(dev);
	}

	return ret;
}

static void spi_cc13xx_cc26xx_dma_finish(const struct device *dev, int status)
{
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	bool is_slave = SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(ctx->config->operation);

	if (status) {
		LOG_ERR("Transfer failed (%d), stopping DMA and flushing FIFOs", status);
	} else {
		LOG_DBG("Transfer done, %s completing", is_slave ? "slave" : "releasing CS and");
	}

	spi_cc13xx_cc26xx_dma_halt(dev);
	if (status) {
		spi_cc13xx_cc26xx_reset_txrx_fifos(dev);
	}
	data->dma_status_flags = 0;

	if (!is_slave) {
		spi_context_cs_control(ctx, false);
	}
	spi_cc13xx_cc26xx_xfer_pm_put(dev);
	spi_context_complete(ctx, dev, status);
}

static void spi_cc13xx_cc26xx_isr(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	uint32_t status;
	int ret;

	unsigned int key = irq_lock();

	status = SPIIntStatus(cfg->base, true);

	LOG_DBG("SPI IRQ: MIS=0x%x (RX done %d, TX done %d, ovf %d)", status,
		!!(status & SPI_DMA_DONE_RX), !!(status & SPI_DMA_DONE_TX),
		!!(status & SPI_RXFIFO_OVF));

	if (!status) {
		irq_unlock(key);
		return;
	}

	if (status & SPI_RXFIFO_OVF) {
		LOG_ERR("RX FIFO overflow");
		spi_cc13xx_cc26xx_dma_finish(dev, -EIO);
		irq_unlock(key);
		return;
	}

	/* Mask it now: MIS stays set after SPIDMADisable (ISR storm) */
	if (status & SPI_DMA_DONE_RX) {
		SPIDMADisable(cfg->base, SPI_DMA_RX);
		spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_rx);
		SPIIntDisable(cfg->base, SPI_DMA_DONE_RX);
		data->dma_status_flags |= SPI_CC13XX_CC26XX_DMA_RX_DONE;
	}

	if (status & SPI_DMA_DONE_TX) {
		SPIDMADisable(cfg->base, SPI_DMA_TX);
		spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_tx);
		SPIIntDisable(cfg->base, SPI_DMA_DONE_TX);
		data->dma_status_flags |= SPI_CC13XX_CC26XX_DMA_TX_DONE;
	}

	/* Controller: wait for both. Peripheral: TX and RX finish independently */
	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(ctx->config->operation)) {
		bool rx_done = data->dma_status_flags & SPI_CC13XX_CC26XX_DMA_RX_DONE;
		bool tx_done = data->dma_status_flags & SPI_CC13XX_CC26XX_DMA_TX_DONE;

		/* Do not halt both channels here: the controller is still clocking */
		if (tx_done) {
			data->dma_tx_frames += data->dma_tx_xfer_len;
			data->dma_status_flags &= ~SPI_CC13XX_CC26XX_DMA_TX_DONE;
			spi_context_update_tx(ctx, SPI_CC13XX_CC26XX_DFS,
					      ctx->tx_len ? data->dma_tx_xfer_len : 0);
		}

		if (rx_done) {
			data->dma_rx_frames += data->dma_rx_xfer_len;
			data->dma_status_flags &= ~SPI_CC13XX_CC26XX_DMA_RX_DONE;
			spi_context_update_rx(ctx, SPI_CC13XX_CC26XX_DFS,
					      ctx->rx_len ? data->dma_rx_xfer_len : 0);
		}

		if (data->dma_tx_frames >= data->dma_total_frames &&
		    data->dma_rx_frames >= data->dma_total_frames) {
			LOG_DBG("Slave: all done (%u frames)", data->dma_total_frames);
			spi_cc13xx_cc26xx_dma_finish(dev, 0);
			irq_unlock(key);
			return;
		}

		/*
		 * A direction that ran out of application data must keep going on the dummy buffers
		 * (TX sends dummy bytes, RX drains into a dummy sink) while the controller clocks
		 * the longer direction, else the RX FIFO overflows or the TX FIFO underruns.
		 */
		if (tx_done && data->dma_tx_frames < data->dma_total_frames) {
			size_t next_tx = spi_context_tx_on(ctx)
						 ? MIN(ctx->tx_len, SPI_CC13XX_CC26XX_MAX_DMA_XFER)
						 : MIN(data->dma_total_frames - data->dma_tx_frames,
						       SPI_CC13XX_CC26XX_MAX_DMA_XFER);

			data->dma_tx_xfer_len = next_tx;
			ret = spi_cc13xx_cc26xx_dma_load_tx(dev, next_tx);
			if (ret) {
				spi_cc13xx_cc26xx_dma_finish(dev, ret);
				irq_unlock(key);
				return;
			}
			spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_tx);
			SPIIntClear(cfg->base, SPI_DMA_DONE_TX);
			SPIIntEnable(cfg->base, SPI_DMA_DONE_TX);
			ret = dma_start(cfg->dma_dev, cfg->dma_channel_tx);
			if (ret) {
				spi_cc13xx_cc26xx_dma_finish(dev, ret);
				irq_unlock(key);
				return;
			}
			SPIDMAEnable(cfg->base, SPI_DMA_TX);
			LOG_DBG("Slave: re-armed TX %u frames (%s)", next_tx,
				spi_context_tx_on(ctx) ? "buf" : "dummy");
		}

		if (rx_done && data->dma_rx_frames < data->dma_total_frames) {
			size_t next_rx = spi_context_rx_on(ctx)
						 ? MIN(ctx->rx_len, SPI_CC13XX_CC26XX_MAX_DMA_XFER)
						 : MIN(data->dma_total_frames - data->dma_rx_frames,
						       SPI_CC13XX_CC26XX_MAX_DMA_XFER);

			data->dma_rx_xfer_len = next_rx;
			ret = spi_cc13xx_cc26xx_dma_load_rx(dev, next_rx);
			if (ret) {
				spi_cc13xx_cc26xx_dma_finish(dev, ret);
				irq_unlock(key);
				return;
			}
			spi_cc13xx_cc26xx_dma_done_clear(cfg->dma_channel_rx);
			SPIIntClear(cfg->base, SPI_DMA_DONE_RX);
			SPIIntEnable(cfg->base, SPI_DMA_DONE_RX);
			ret = dma_start(cfg->dma_dev, cfg->dma_channel_rx);
			if (ret) {
				spi_cc13xx_cc26xx_dma_finish(dev, ret);
				irq_unlock(key);
				return;
			}
			SPIDMAEnable(cfg->base, SPI_DMA_RX);
			LOG_DBG("Slave: re-armed RX %u frames (%s)", next_rx,
				spi_context_rx_on(ctx) ? "buf" : "dummy");
		}

		irq_unlock(key);
		return;

	} else {
		if (data->dma_status_flags !=
		    (SPI_CC13XX_CC26XX_DMA_RX_DONE | SPI_CC13XX_CC26XX_DMA_TX_DONE)) {
			LOG_DBG("Chunk half done (flags 0x%x), waiting for the other channel",
				data->dma_status_flags);
			irq_unlock(key);
			return;
		}
		LOG_DBG("Chunk of %u/%u frame(s) done (TX and RX)", data->dma_tx_xfer_len,
			data->dma_rx_xfer_len);

		spi_context_update_tx(ctx, SPI_CC13XX_CC26XX_DFS,
				      ctx->tx_len ? data->dma_tx_xfer_len : 0);
		spi_context_update_rx(ctx, SPI_CC13XX_CC26XX_DFS,
				      ctx->rx_len ? data->dma_rx_xfer_len : 0);

		ret = spi_cc13xx_cc26xx_dma_prime(dev);
		if (ret) {
			spi_cc13xx_cc26xx_dma_finish(dev, ret < 0 ? ret : 0);
		}
	}

	irq_unlock(key);
}

static void spi_cc13xx_cc26xx_dma_abort(const struct device *dev)
{
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	unsigned int key = irq_lock();

	LOG_WRN("Aborting DMA transfer (flags 0x%x, tx %u / rx %u frame(s) in chunk)",
		data->dma_status_flags, data->dma_tx_xfer_len, data->dma_rx_xfer_len);

	spi_cc13xx_cc26xx_dma_halt(dev);
	spi_cc13xx_cc26xx_reset_txrx_fifos(dev);
	data->dma_status_flags = 0;
	if (ctx->config != NULL && !SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(ctx->config->operation)) {
		spi_context_cs_control(ctx, false);
	}
	spi_cc13xx_cc26xx_xfer_pm_put(dev);
#ifdef CONFIG_MULTITHREADING
	/* The ISR may have completed the transfer just before the abort */
	k_sem_reset(&ctx->sync);
#endif

	irq_unlock(key);
}

static int spi_cc13xx_cc26xx_transceive_dma(const struct device *dev,
					    const struct spi_config *config,
					    const struct spi_buf_set *tx_bufs,
					    const struct spi_buf_set *rx_bufs, spi_callback_t cb,
					    void *userdata)
{
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;
	bool is_slave = SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation);
	int err;

	spi_context_lock(ctx, cb != NULL, cb, userdata, config);

	err = spi_cc13xx_cc26xx_configure(dev, config);
	if (err) {
		goto err_release;
	}

	spi_context_buffers_setup(ctx, tx_bufs, rx_bufs, SPI_CC13XX_CC26XX_DFS);

	/* Peripheral: one DMA buffer only, re-arming is too slow */
	if (is_slave) {
		if (spi_context_total_tx_len(ctx) > SPI_CC13XX_CC26XX_MAX_DMA_XFER ||
		    spi_context_total_rx_len(ctx) > SPI_CC13XX_CC26XX_MAX_DMA_XFER) {
			LOG_ERR("Slave DMA transfer exceeds max (%u frames)",
				SPI_CC13XX_CC26XX_MAX_DMA_XFER);
			err = -EINVAL;
			spi_cc13xx_cc26xx_slave_pm_lock_put(data);
			goto err_release;
		}
	}

	LOG_DBG("%s DMA transceive (%s): %u frame(s) TX, %u frame(s) RX, %u Hz",
		cb ? "Async" : "Sync", is_slave ? "peripheral" : "controller",
		(unsigned int)spi_context_total_tx_len(ctx),
		(unsigned int)spi_context_total_rx_len(ctx), (unsigned int)config->frequency);

	spi_cc13xx_cc26xx_xfer_pm_get(dev);

	if (is_slave) {
		data->dma_status_flags = 0;
		data->dma_tx_frames = 0;
		data->dma_rx_frames = 0;
		data->dma_total_frames =
			MAX(spi_context_total_tx_len(ctx), spi_context_total_rx_len(ctx));
		spi_cc13xx_cc26xx_reset_txrx_fifos(dev);
	} else {
		spi_context_cs_control(ctx, true);
	}

	err = spi_cc13xx_cc26xx_dma_prime(dev);
	if (err < 0) {
		if (!is_slave) {
			spi_context_cs_control(ctx, false);
		}
		spi_cc13xx_cc26xx_xfer_pm_put(dev);
		if (is_slave) {
			spi_cc13xx_cc26xx_slave_pm_lock_put(data);
		}
		goto err_release;
	}

	if (err > 0) {
		spi_cc13xx_cc26xx_dma_finish(dev, 0);
	}

	return 0;

err_release:
	spi_context_release(ctx, err);
	return err;
}
#endif /* CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN */

static int spi_cc13xx_cc26xx_transceive(const struct device *dev, const struct spi_config *config,
					const struct spi_buf_set *tx_bufs,
					const struct spi_buf_set *rx_bufs)
{
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	int ret;

	if (cfg->dma_dev == NULL) {
		LOG_DBG("No DMA channels in devicetree, polled transceive");
		return spi_cc13xx_cc26xx_transceive_poll(dev, config, tx_bufs, rx_bufs);
	}

	ret = spi_cc13xx_cc26xx_transceive_dma(dev, config, tx_bufs, rx_bufs, NULL, NULL);
	if (ret) {
		LOG_ERR("Failed to start DMA transceive: %d", ret);
		return ret;
	}

	ret = spi_context_wait_for_completion(&data->ctx);
	if (ret == -ETIMEDOUT) {
		LOG_ERR("DMA transceive timed out");
		spi_cc13xx_cc26xx_dma_abort(dev);
	} else {
		LOG_DBG("Sync DMA transceive returned %d", ret);
	}

	spi_context_release(&data->ctx, ret);

	return ret;
#else
	return spi_cc13xx_cc26xx_transceive_poll(dev, config, tx_bufs, rx_bufs);
#endif
}

#ifdef CONFIG_SPI_ASYNC
static int spi_cc13xx_cc26xx_transceive_async(const struct device *dev,
					      const struct spi_config *config,
					      const struct spi_buf_set *tx_bufs,
					      const struct spi_buf_set *rx_bufs, spi_callback_t cb,
					      void *userdata)
{
#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;

	if (cb == NULL) {
		LOG_ERR("Asynchronous transfers require a callback function");
		return -EINVAL;
	}

	if (cfg->dma_dev == NULL) {
		LOG_ERR("Asynchronous transfers require DMA channels in devicetree");
		return -ENOTSUP;
	}

	return spi_cc13xx_cc26xx_transceive_dma(dev, config, tx_bufs, rx_bufs, cb, userdata);
#else
	ARG_UNUSED(dev);
	ARG_UNUSED(config);
	ARG_UNUSED(tx_bufs);
	ARG_UNUSED(rx_bufs);
	ARG_UNUSED(cb);
	ARG_UNUSED(userdata);

	LOG_ERR("Asynchronous transfers require CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN");
	return -ENOTSUP;
#endif
}
#endif /* CONFIG_SPI_ASYNC */

static int spi_cc13xx_cc26xx_release(const struct device *dev,
				     const struct spi_config *config)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	struct spi_context *ctx = &data->ctx;

	if (!spi_context_configured(ctx, config)) {
		return -EINVAL;
	}

	if (SPI_HW_BUSY(cfg->base)) {
		return -EBUSY;
	}

	if (SPI_CC13XX_CC26XX_CONFIG_IS_SLAVE(config->operation)) {
		spi_cc13xx_cc26xx_slave_pm_lock_put(data);
	}

	spi_context_unlock_unconditionally(ctx);
	return 0;
}

static void spi_cc13xx_cc26xx_power_on(const struct spi_cc13xx_cc26xx_config *cfg)
{
#ifdef CONFIG_PM
	/* Through TI Power, so other drivers can't turn the shared domain off */
	Power_setDependency(cfg->power_res_id);
#else
	PRCMPowerDomainOn(cfg->prcm_domain);
	while (PRCMPowerDomainsAllOn(cfg->prcm_domain) != PRCM_DOMAIN_POWER_ON) {
	}
	PRCMPeripheralRunEnable(cfg->prcm_periph);
	PRCMPeripheralSleepEnable(cfg->prcm_periph);
	PRCMPeripheralDeepSleepEnable(cfg->prcm_periph);
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
	}
#endif
}

static void spi_cc13xx_cc26xx_power_off(const struct spi_cc13xx_cc26xx_config *cfg)
{
#ifdef CONFIG_PM
	Power_releaseDependency(cfg->power_res_id);
#else
	PRCMPeripheralRunDisable(cfg->prcm_periph);
	PRCMPeripheralSleepDisable(cfg->prcm_periph);
	PRCMPeripheralDeepSleepDisable(cfg->prcm_periph);
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
	}
#endif
}

#ifdef CONFIG_PM_DEVICE
static int spi_cc13xx_cc26xx_pm_action(const struct device *dev,
				       enum pm_device_action action)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;

	switch (action) {
	case PM_DEVICE_ACTION_RESUME:
		spi_cc13xx_cc26xx_power_on(cfg);
		/* SPI is disabled: the next transfer must configure it again */
		data->ctx.config = NULL;
		break;

	case PM_DEVICE_ACTION_SUSPEND:
#if defined(CONFIG_PM) && defined(CONFIG_SPI_SLAVE)
		/* The peripheral standby lock should prevent this */
		if (data->slave_pm_lock_held) {
			return -EBUSY;
		}
#endif
		SPI_HW_DISABLE(cfg->base);
		spi_cc13xx_cc26xx_power_off(cfg);
		break;

	default:
		return -ENOTSUP;
	}

	return 0;
}
#endif /* CONFIG_PM_DEVICE */

static DEVICE_API(spi, spi_cc13xx_cc26xx_driver_api) = {
	.transceive = spi_cc13xx_cc26xx_transceive,
	.release = spi_cc13xx_cc26xx_release,
#ifdef CONFIG_SPI_ASYNC
	.transceive_async = spi_cc13xx_cc26xx_transceive_async,
#endif
#ifdef CONFIG_SPI_RTIO
	.iodev_submit = spi_rtio_iodev_default_submit,
#endif
};

static int spi_cc13xx_cc26xx_init(const struct device *dev)
{
	const struct spi_cc13xx_cc26xx_config *cfg = dev->config;
	struct spi_cc13xx_cc26xx_data *data = dev->data;
	int err;

	spi_cc13xx_cc26xx_power_on(cfg);

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
	if (cfg->dma_dev != NULL) {
		if (!device_is_ready(cfg->dma_dev)) {
			LOG_ERR("DMA not ready");
			err = -ENODEV;
			goto err_power_off;
		}
		spi_cc13xx_cc26xx_dma_xfer_config(dev);
		cfg->irq_config_func();
		LOG_INF("%s: DMA enabled (TX ch%u, RX ch%u)", dev->name, cfg->dma_channel_tx,
			cfg->dma_channel_rx);
	} else {
		LOG_INF("%s: no \"dmas\" in devicetree, using polled transfers", dev->name);
	}
#endif

	err = spi_context_cs_configure_all(&data->ctx);
	if (err < 0) {
		goto err_power_off;
	}

	spi_context_unlock_unconditionally(&data->ctx);

	return 0;

err_power_off:
	spi_cc13xx_cc26xx_power_off(cfg);
	return err;
}

/* Pick the clock and domain by base address: n is the index among enabled nodes */
#define SPI_CC13XX_CC26XX_PRCM_PERIPH(n)                                                           \
	(DT_INST_REG_ADDR(n) == SPI_HW_BASE0 ? PRCM_PERIPH_SSI0 : PRCM_PERIPH_SSI1)
#define SPI_CC13XX_CC26XX_PRCM_DOMAIN(n)                                                           \
	(DT_INST_REG_ADDR(n) == SPI_HW_BASE0 ? PRCM_DOMAIN_SERIAL : PRCM_DOMAIN_PERIPH)
#ifdef CONFIG_PM
#define SPI_CC13XX_CC26XX_POWER_RES_INIT(n)                                                        \
	.power_res_id = DT_INST_REG_ADDR(n) == SPI_HW_BASE0 ? PowerCC26XX_PERIPH_SSI0              \
							    : PowerCC26XX_PERIPH_SSI1,
#else
#define SPI_CC13XX_CC26XX_POWER_RES_INIT(n)
#endif
#define SPI_CC13XX_CC26XX_CHECK_BASE(n)                                                            \
	BUILD_ASSERT(DT_INST_REG_ADDR(n) == SPI_HW_BASE0 || DT_INST_REG_ADDR(n) == SPI_HW_BASE1,   \
		     "unknown CC13xx / CC26xx SPI base address");

#ifdef CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN
#define SPI_CC13XX_CC26XX_DMA_INIT(n)                                                              \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(n, dmas),                                                \
		    (.dma_dev = DEVICE_DT_GET(DT_INST_DMAS_CTLR_BY_NAME(n, tx)),                   \
		     .dma_channel_tx = DT_INST_DMAS_CELL_BY_NAME(n, tx, channel),                  \
		     .dma_channel_rx = DT_INST_DMAS_CELL_BY_NAME(n, rx, channel),),                \
		    (.dma_dev = NULL,))

#define SPI_CC13XX_CC26XX_IRQ_CONFIG_FUNC(n)                                                       \
	static void spi_cc13xx_cc26xx_irq_config_##n(void)                                         \
	{                                                                                          \
		IRQ_CONNECT(DT_INST_IRQN(n), DT_INST_IRQ(n, priority), spi_cc13xx_cc26xx_isr,      \
			    DEVICE_DT_INST_GET(n), 0);                                             \
		irq_enable(DT_INST_IRQN(n));                                                       \
	}

#define SPI_CC13XX_CC26XX_IRQ_CFG_INIT(n) .irq_config_func = spi_cc13xx_cc26xx_irq_config_##n,
#else
#define SPI_CC13XX_CC26XX_DMA_INIT(n)
#define SPI_CC13XX_CC26XX_IRQ_CONFIG_FUNC(n)
#define SPI_CC13XX_CC26XX_IRQ_CFG_INIT(n)
#endif /* CONFIG_SPI_CC13XX_CC26XX_DMA_DRIVEN */

#ifdef CONFIG_SOC_SERIES_CC13X4_CC26X4
#define SPI_CC13XX_CC26XX_GPIO_INIT .gpio_dev = DEVICE_DT_GET(DT_NODELABEL(gpio0)),
#else
#define SPI_CC13XX_CC26XX_GPIO_INIT
#endif

#define SPI_CC13XX_CC26XX_INIT(n)                                                                  \
	SPI_CC13XX_CC26XX_CHECK_BASE(n)                                                            \
	PINCTRL_DT_INST_DEFINE(n);                                                                 \
	SPI_CC13XX_CC26XX_IRQ_CONFIG_FUNC(n)                                                       \
	PM_DEVICE_DT_INST_DEFINE(n, spi_cc13xx_cc26xx_pm_action);                                  \
	static const struct spi_cc13xx_cc26xx_config spi_cc13xx_cc26xx_config_##n = {              \
		.base = DT_INST_REG_ADDR(n),                                                       \
		.prcm_periph = SPI_CC13XX_CC26XX_PRCM_PERIPH(n),                                   \
		.prcm_domain = SPI_CC13XX_CC26XX_PRCM_DOMAIN(n),                                   \
		.pcfg = PINCTRL_DT_INST_DEV_CONFIG_GET(n),                                         \
		SPI_CC13XX_CC26XX_GPIO_INIT SPI_CC13XX_CC26XX_POWER_RES_INIT(n)                    \
			SPI_CC13XX_CC26XX_IRQ_CFG_INIT(n) SPI_CC13XX_CC26XX_DMA_INIT(n)};          \
	static struct spi_cc13xx_cc26xx_data spi_cc13xx_cc26xx_data_##n = {                        \
		SPI_CONTEXT_INIT_LOCK(spi_cc13xx_cc26xx_data_##n, ctx),                            \
		SPI_CONTEXT_INIT_SYNC(spi_cc13xx_cc26xx_data_##n, ctx),                            \
		SPI_CONTEXT_CS_GPIOS_INITIALIZE(DT_DRV_INST(n), ctx)};                             \
	SPI_DEVICE_DT_INST_DEFINE(n, spi_cc13xx_cc26xx_init, PM_DEVICE_DT_INST_GET(n),             \
				  &spi_cc13xx_cc26xx_data_##n, &spi_cc13xx_cc26xx_config_##n,      \
				  POST_KERNEL, CONFIG_SPI_INIT_PRIORITY,                           \
				  &spi_cc13xx_cc26xx_driver_api)

DT_INST_FOREACH_STATUS_OKAY(SPI_CC13XX_CC26XX_INIT)
