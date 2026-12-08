/*
 * Copyright (c) 2019 Brett Witherspoon
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc13xx_cc26xx_uart

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/pinctrl.h>
#include <zephyr/irq.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/policy.h>
#include <zephyr/sys/atomic.h>
#include <errno.h>
#include <driverlib/uart.h>
#include <driverlib/prcm.h>
#include <inc/hw_memmap.h>

#ifdef CONFIG_PM
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26X2.h>
#endif

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
#include <string.h>
#include <zephyr/drivers/dma.h>
#include <zephyr/arch/cpu.h>
#include <zephyr/sys/sys_io.h>
#include <inc/hw_udma.h>
#include <inc/hw_uart.h>

#define UART_CC13XX_BURST_LEN 4

/* Longest single uDMA transfer (8-bit items) */
#define UART_CC13XX_DMA_MAX_LEN 1024

#define UART_CC13XX_TX_FIFO_DEPTH 32

/* Receive errors that stop an async reception with UART_RX_STOPPED */
#define UART_CC13XX_RX_ERR_INTS (UART_INT_OE | UART_INT_BE | UART_INT_PE | UART_INT_FE)

#define UART_CC13XX_DT_INST_DMA_CTLR(n, name)    DEVICE_DT_GET(DT_INST_DMAS_CTLR_BY_NAME(n, name))
#define UART_CC13XX_DT_INST_DMA_CHANNEL(n, name) DT_INST_DMAS_CELL_BY_NAME(n, name, channel)
#endif /* CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN */

#define _UART_CC13XX_INST_HAS_DMAS_OR(n) || DT_INST_NODE_HAS_PROP(n, dmas)
#define UART_CC13XX_ANY_INST_HAS_DMAS (0 DT_INST_FOREACH_STATUS_OKAY(_UART_CC13XX_INST_HAS_DMAS_OR))

#define UART_CC13XX_IS_UART0(n) (DT_INST_REG_ADDR(n) == UART0_BASE)

#if CONFIG_SOC_SERIES_CC13X4_CC26X4
#define UART_CC13XX_PRCM_PERIPH(n)                                                                 \
	(DT_INST_REG_ADDR(n) == UART0_BASE   ? PRCM_PERIPH_UART0                                   \
	 : DT_INST_REG_ADDR(n) == UART1_BASE ? PRCM_PERIPH_UART1                                   \
	 : DT_INST_REG_ADDR(n) == UART2_BASE ? PRCM_PERIPH_UART2                                   \
					     : PRCM_PERIPH_UART3)
#else
#define UART_CC13XX_PRCM_PERIPH(n)                                                                 \
	(DT_INST_REG_ADDR(n) == UART0_BASE ? PRCM_PERIPH_UART0 : PRCM_PERIPH_UART1)
#endif /* CONFIG_SOC_SERIES_CC13X4_CC26X4 */

#define UART_CC13XX_POWER_RES_ID(n)                                                                \
	(DT_INST_REG_ADDR(n) == UART0_BASE   ? PowerCC26XX_PERIPH_UART0                            \
	 : DT_INST_REG_ADDR(n) == UART1_BASE ? PowerCC26X2_PERIPH_UART1                            \
					     : PowerCC26XX_DOMAIN_PERIPH)

#if CONFIG_SOC_SERIES_CC13X4_CC26X4
#define UART_CC13XX_CHECK_BASE(n)                                                                  \
	BUILD_ASSERT(DT_INST_REG_ADDR(n) == UART0_BASE || DT_INST_REG_ADDR(n) == UART1_BASE ||     \
			     DT_INST_REG_ADDR(n) == UART2_BASE ||                                  \
			     DT_INST_REG_ADDR(n) == UART3_BASE,                                    \
		     "unknown CC13XX / CC26XX UART base address");
#else
#define UART_CC13XX_CHECK_BASE(n)                                                                  \
	BUILD_ASSERT(DT_INST_REG_ADDR(n) == UART0_BASE || DT_INST_REG_ADDR(n) == UART1_BASE,       \
		     "unknown CC13XX / CC26XX UART base address");
#endif /* CONFIG_SOC_SERIES_CC13X4_CC26X4 */

struct uart_cc13xx_cc26xx_config {
	uint32_t reg;
	uint32_t sys_clk_freq;
	uint32_t prcm_domain;
	uint32_t prcm_periph;
#ifdef CONFIG_PM
	uint16_t power_res_id;
#endif
#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
	unsigned int irq;
#endif
#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
	const struct device *dma_dev;
	uint8_t dma_channel_tx;
	uint8_t dma_channel_rx;
#endif
};

enum uart_cc13xx_cc26xx_pm_locks {
	UART_CC13XX_CC26XX_PM_LOCK_TX,
	UART_CC13XX_CC26XX_PM_LOCK_RX,
	UART_CC13XX_CC26XX_PM_LOCK_COUNT,
};

struct uart_cc13xx_cc26xx_data {
	struct uart_config uart_config;
	const struct pinctrl_dev_config *pcfg;
#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
	uart_irq_callback_user_data_t callback;
	void *user_data;
#endif
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
	bool tx_irq_enabled;
#endif
#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
	const struct device *dev;

	uart_callback_t async_callback;
	void *async_user_data;

	struct k_work_delayable tx_timeout_work;
	const uint8_t *tx_buf;
	size_t tx_len;
	/* Uptime (ticks) at which the active transmission times out, 0: none */
	int64_t tx_deadline;
	/* DMA done, waiting for the UART to drain (EOT) */
	bool tx_draining;
	/* uDMA cannot read flash: such TX data is copied here */
	uint8_t tx_scratch_buf[CONFIG_UART_CC13XX_CC26XX_DMA_SCRATCH_BUFFER_SIZE];

	uint8_t *rx_buf;
	size_t rx_len;
	size_t rx_processed_len;
	uint8_t *rx_next_buf;
	size_t rx_next_len;
	/* Changes on each RX start and stop: detects a restart from a callback */
	uint32_t rx_session;

	struct k_work_delayable rx_timeout_work;
	int32_t rx_timeout;
	size_t rx_last_count;
	int64_t rx_last_change;
	/* Flush the RX FIFO on the next rx_enable() */
	bool rx_discard_fifo;
#endif
#ifdef CONFIG_PM
	ATOMIC_DEFINE(pm_lock, UART_CC13XX_CC26XX_PM_LOCK_COUNT);
	Power_NotifyObj post_notify;
#endif
};

/*
 * Keep the SoC out of standby while a transfer is active. The device is also
 * marked busy so that system-managed device PM does not suspend it.
 */
static inline void uart_cc13xx_cc26xx_pm_lock_get(const struct device *dev,
						  enum uart_cc13xx_cc26xx_pm_locks type)
{
#ifdef CONFIG_PM
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	if (!atomic_test_and_set_bit(data->pm_lock, type)) {
		pm_policy_state_lock_get(PM_STATE_RUNTIME_IDLE, PM_ALL_SUBSTATES);
		pm_policy_state_lock_get(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
		pm_device_busy_set(dev);
	}
#else
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
#endif
}

static inline void uart_cc13xx_cc26xx_pm_lock_put(const struct device *dev,
						  enum uart_cc13xx_cc26xx_pm_locks type)
{
#ifdef CONFIG_PM
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	if (atomic_test_and_clear_bit(data->pm_lock, type)) {
		pm_policy_state_lock_put(PM_STATE_STANDBY, PM_ALL_SUBSTATES);
		pm_policy_state_lock_put(PM_STATE_RUNTIME_IDLE, PM_ALL_SUBSTATES);
		if (!atomic_test_bit(data->pm_lock, UART_CC13XX_CC26XX_PM_LOCK_TX) &&
		    !atomic_test_bit(data->pm_lock, UART_CC13XX_CC26XX_PM_LOCK_RX)) {
			pm_device_busy_clear(dev);
		}
	}
#else
	ARG_UNUSED(dev);
	ARG_UNUSED(type);
#endif
}

/* A suspended UART must not be accessed (bus fault) */
static inline bool uart_cc13xx_cc26xx_is_active(const struct device *dev)
{
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	(void)pm_device_state_get(dev, &state);
	return state == PM_DEVICE_STATE_ACTIVE;
}

#ifdef CONFIG_PM
/* UART2/3 have no TI Power resource: they gate their own clock */
#define UART_CC13XX_OWN_CLOCK(config) ((config)->power_res_id == PowerCC26XX_DOMAIN_PERIPH)
#endif

static void uart_cc13xx_cc26xx_power_on(const struct uart_cc13xx_cc26xx_config *config)
{
	unsigned int key;

#ifdef CONFIG_PM
	Power_setDependency(config->power_res_id);
	if (!UART_CC13XX_OWN_CLOCK(config)) {
		return;
	}
#else
	PRCMPowerDomainOn(config->prcm_domain);
	while (PRCMPowerDomainsAllOn(config->prcm_domain) != PRCM_DOMAIN_POWER_ON) {
	}
#endif
	/* The clock gate registers are shared by all UARTs */
	key = irq_lock();
	PRCMPeripheralRunEnable(config->prcm_periph);
	PRCMPeripheralSleepEnable(config->prcm_periph);
	PRCMPeripheralDeepSleepEnable(config->prcm_periph);
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
	}
	irq_unlock(key);
}

#ifdef CONFIG_PM_DEVICE
static void uart_cc13xx_cc26xx_power_off(const struct uart_cc13xx_cc26xx_config *config)
{
	unsigned int key;

#ifdef CONFIG_PM
	if (!UART_CC13XX_OWN_CLOCK(config)) {
		Power_releaseDependency(config->power_res_id);
		return;
	}
#endif
	key = irq_lock();
	PRCMPeripheralRunDisable(config->prcm_periph);
	PRCMPeripheralSleepDisable(config->prcm_periph);
	PRCMPeripheralDeepSleepDisable(config->prcm_periph);
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
	}
	irq_unlock(key);
#ifdef CONFIG_PM
	Power_releaseDependency(config->power_res_id);
#endif
}
#endif /* CONFIG_PM_DEVICE */

static int uart_cc13xx_cc26xx_poll_in(const struct device *dev, unsigned char *c)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	/* The RX DMA owns the FIFO while uart_rx_enable() is active */
	if (data->rx_len) {
		return -EBUSY;
	}
#endif

	if (!uart_cc13xx_cc26xx_is_active(dev) || !UARTCharsAvail(config->reg)) {
		return -1;
	}
	*c = (unsigned char)UARTCharGetNonBlocking(config->reg);
	return 0;
}

static void uart_cc13xx_cc26xx_poll_out(const struct device *dev, unsigned char c)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	unsigned int key;

	/* Locked: a poll_out from an ISR could fill the FIFO in between */
	for (;;) {
		key = irq_lock();
		if (!uart_cc13xx_cc26xx_is_active(dev)) {
			irq_unlock(key);
			return;
		}
		if (UARTSpaceAvail(config->reg)) {
			break;
		}
		irq_unlock(key);
	}
	UARTCharPutNonBlocking(config->reg, c);
	irq_unlock(key);
#ifdef CONFIG_PM
	/* Do not let the CPU enter standby before the character is out */
	while (UARTBusy(config->reg)) {
	}
#endif
}

static int uart_cc13xx_cc26xx_err_check(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	uint32_t flags = UARTRxErrorGet(config->reg);
	int error = 0;

	error |= (flags & UART_RXERROR_FRAMING) ? UART_ERROR_FRAMING : 0;
	error |= (flags & UART_RXERROR_PARITY) ? UART_ERROR_PARITY : 0;
	error |= (flags & UART_RXERROR_BREAK) ? UART_BREAK : 0;
	error |= (flags & UART_RXERROR_OVERRUN) ? UART_ERROR_OVERRUN : 0;

	UARTRxErrorClear(config->reg);
	/* Also acknowledge the error interrupts, otherwise they stay pending */
	UARTIntClear(config->reg, UART_INT_OE | UART_INT_BE | UART_INT_PE | UART_INT_FE);
	return error;
}

static int uart_cc13xx_cc26xx_cfg_to_hw(const struct uart_config *cfg, uint32_t *line_ctrl_out,
					bool *flow_ctrl_out)
{
	uint32_t line_ctrl = 0;
	bool flow_ctrl;

	switch (cfg->parity) {
	case UART_CFG_PARITY_NONE:
		line_ctrl |= UART_CONFIG_PAR_NONE;
		break;
	case UART_CFG_PARITY_ODD:
		line_ctrl |= UART_CONFIG_PAR_ODD;
		break;
	case UART_CFG_PARITY_EVEN:
		line_ctrl |= UART_CONFIG_PAR_EVEN;
		break;
	case UART_CFG_PARITY_MARK:
		line_ctrl |= UART_CONFIG_PAR_ONE;
		break;
	case UART_CFG_PARITY_SPACE:
		line_ctrl |= UART_CONFIG_PAR_ZERO;
		break;
	default:
		return -EINVAL;
	}

	switch (cfg->stop_bits) {
	case UART_CFG_STOP_BITS_1:
		line_ctrl |= UART_CONFIG_STOP_ONE;
		break;
	case UART_CFG_STOP_BITS_2:
		line_ctrl |= UART_CONFIG_STOP_TWO;
		break;
	case UART_CFG_STOP_BITS_0_5:
	case UART_CFG_STOP_BITS_1_5:
		return -ENOTSUP;
	default:
		return -EINVAL;
	}

	switch (cfg->data_bits) {
	case UART_CFG_DATA_BITS_5:
		line_ctrl |= UART_CONFIG_WLEN_5;
		break;
	case UART_CFG_DATA_BITS_6:
		line_ctrl |= UART_CONFIG_WLEN_6;
		break;
	case UART_CFG_DATA_BITS_7:
		line_ctrl |= UART_CONFIG_WLEN_7;
		break;
	case UART_CFG_DATA_BITS_8:
		line_ctrl |= UART_CONFIG_WLEN_8;
		break;
	default:
		return -EINVAL;
	}

	switch (cfg->flow_ctrl) {
	case UART_CFG_FLOW_CTRL_NONE:
		flow_ctrl = false;
		break;
	case UART_CFG_FLOW_CTRL_RTS_CTS:
		flow_ctrl = true;
		break;
	case UART_CFG_FLOW_CTRL_DTR_DSR:
		return -ENOTSUP;
	default:
		return -EINVAL;
	}

	*line_ctrl_out = line_ctrl;
	*flow_ctrl_out = flow_ctrl;
	return 0;
}

static int uart_cc13xx_cc26xx_apply_config(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	const struct uart_config *cfg = &data->uart_config;
	uint32_t line_ctrl;
	bool flow_ctrl;
	int ret;

	ret = uart_cc13xx_cc26xx_cfg_to_hw(cfg, &line_ctrl, &flow_ctrl);
	if (ret) {
		return ret;
	}

	UARTConfigSetExpClk(config->reg, config->sys_clk_freq, cfg->baudrate, line_ctrl);
	UARTIntClear(config->reg, UART_INT_OE | UART_INT_BE | UART_INT_PE | UART_INT_FE |
					  UART_INT_RT | UART_INT_TX | UART_INT_RX | UART_INT_CTS);

	if (flow_ctrl) {
		UARTHwFlowControlEnable(config->reg);
	} else {
		UARTHwFlowControlDisable(config->reg);
	}

	UARTEnable(config->reg);
	UARTFIFODisable(config->reg);

	return 0;
}

static int uart_cc13xx_cc26xx_configure(const struct device *dev, const struct uart_config *cfg)
{
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	uint32_t line_ctrl;
	bool flow_ctrl;
	int ret;

	ret = uart_cc13xx_cc26xx_cfg_to_hw(cfg, &line_ctrl, &flow_ctrl);
	if (ret) {
		return ret;
	}

	data->uart_config = *cfg;

	/* Applied on resume */
	if (!uart_cc13xx_cc26xx_is_active(dev)) {
		return 0;
	}

	return uart_cc13xx_cc26xx_apply_config(dev);
}

#ifdef CONFIG_UART_USE_RUNTIME_CONFIGURE
static int uart_cc13xx_cc26xx_config_get(const struct device *dev, struct uart_config *cfg)
{
	*cfg = ((struct uart_cc13xx_cc26xx_data *)dev->data)->uart_config;
	return 0;
}
#endif

#ifdef CONFIG_UART_INTERRUPT_DRIVEN

static int uart_cc13xx_cc26xx_fifo_fill(const struct device *dev, const uint8_t *buf, int len)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	int n = 0;

	while (n < len && UARTSpaceAvail(config->reg)) {
		UARTCharPutNonBlocking(config->reg, buf[n++]);
	}
	return n;
}

static int uart_cc13xx_cc26xx_fifo_read(const struct device *dev, uint8_t *buf, const int len)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	int n = 0;

	while (n < len && UARTCharsAvail(config->reg)) {
		buf[n++] = (uint8_t)UARTCharGetNonBlocking(config->reg);
	}
	return n;
}

static void uart_cc13xx_cc26xx_irq_tx_enable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	uart_cc13xx_cc26xx_pm_lock_get(dev, UART_CC13XX_CC26XX_PM_LOCK_TX);
	data->tx_irq_enabled = true;
	UARTIntEnable(config->reg, UART_INT_TX);

	if (UARTSpaceAvail(config->reg)) {
		NVIC_SetPendingIRQ(config->irq);
	}
}

static void uart_cc13xx_cc26xx_irq_tx_disable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	data->tx_irq_enabled = false;
	UARTIntDisable(config->reg, UART_INT_TX);
	uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_TX);
}

static int uart_cc13xx_cc26xx_irq_tx_ready(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	const struct uart_cc13xx_cc26xx_data *data = dev->data;

	return (data->tx_irq_enabled && UARTSpaceAvail(config->reg)) ? 1 : 0;
}

static void uart_cc13xx_cc26xx_irq_rx_enable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	uart_cc13xx_cc26xx_pm_lock_get(dev, UART_CC13XX_CC26XX_PM_LOCK_RX);
	UARTIntEnable(config->reg, UART_INT_RX | UART_INT_RT);
}

static void uart_cc13xx_cc26xx_irq_rx_disable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	UARTIntDisable(config->reg, UART_INT_RX | UART_INT_RT);
	uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_RX);
}

static int uart_cc13xx_cc26xx_irq_tx_complete(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	return UARTBusy(config->reg) ? 0 : 1;
}

static int uart_cc13xx_cc26xx_irq_rx_ready(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	return UARTCharsAvail(config->reg) ? 1 : 0;
}

static void uart_cc13xx_cc26xx_irq_err_enable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	UARTIntEnable(config->reg, UART_INT_OE | UART_INT_BE | UART_INT_PE | UART_INT_FE);
}

static void uart_cc13xx_cc26xx_irq_err_disable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	UARTIntDisable(config->reg, UART_INT_OE | UART_INT_BE | UART_INT_PE | UART_INT_FE);
}

static int uart_cc13xx_cc26xx_irq_is_pending(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	const struct uart_cc13xx_cc26xx_data *data = dev->data;

	if (UARTIntStatus(config->reg, true)) {
		return 1;
	}
	if (data->tx_irq_enabled && UARTSpaceAvail(config->reg)) {
		return 1;
	}
	return 0;
}

static void uart_cc13xx_cc26xx_irq_update(const struct device *dev)
{
	ARG_UNUSED(dev);
}

static void uart_cc13xx_cc26xx_irq_callback_set(const struct device *dev,
						uart_irq_callback_user_data_t cb, void *user_data)
{
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	data->callback = cb;
	data->user_data = user_data;

#if defined(CONFIG_UART_EXCLUSIVE_API_CALLBACKS) && defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
	data->async_callback = NULL;
	data->async_user_data = NULL;
#endif
}

#endif /* CONFIG_UART_INTERRUPT_DRIVEN */

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN

static void uart_cc13xx_cc26xx_rx_stop(const struct device *dev);

static int uart_cc13xx_cc26xx_async_callback_set(const struct device *dev, uart_callback_t callback,
						 void *user_data)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	/* Async needs DMA: let users fall back to another API */
	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	data->async_callback = callback;
	data->async_user_data = user_data;

#if defined(CONFIG_UART_EXCLUSIVE_API_CALLBACKS) && defined(CONFIG_UART_INTERRUPT_DRIVEN)
	data->callback = NULL;
	data->user_data = NULL;
#endif

	return 0;
}

static int uart_cc13xx_cc26xx_async_tx(const struct device *dev, const uint8_t *buf, size_t len,
				       int32_t timeout)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	uintptr_t addr = POINTER_TO_UINT(buf);
	uintptr_t sram_start = CONFIG_SRAM_BASE_ADDRESS;
	uintptr_t sram_end = sram_start + KB(CONFIG_SRAM_SIZE);
	unsigned int key;
	int ret;

	struct dma_block_config block_cfg_tx = {
		.dest_address = config->reg,
		.source_addr_adj = DMA_ADDR_ADJ_INCREMENT,
		.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE,
		.block_size = len,
	};

	struct dma_config dma_cfg_tx = {
		.dma_slot = 0,
		.channel_direction = MEMORY_TO_PERIPHERAL,
		.block_count = 1,
		.head_block = &block_cfg_tx,
		.source_data_size = 1,
		.dest_data_size = 1,
		.source_burst_length = UART_CC13XX_BURST_LEN,
		.dest_burst_length = UART_CC13XX_BURST_LEN,
		.dma_callback = NULL,
		.user_data = NULL,
	};

	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	if (len == 0) {
		return -EINVAL;
	}

	key = irq_lock();

	if (data->tx_len) {
		irq_unlock(key);
		return -EBUSY;
	}

	if (addr < sram_start || addr >= sram_end || len > sram_end - addr) {
		if (len > sizeof(data->tx_scratch_buf)) {
			irq_unlock(key);
			return -ENOTSUP;
		}
		memcpy(data->tx_scratch_buf, buf, len);
		addr = POINTER_TO_UINT(data->tx_scratch_buf);
	}
	block_cfg_tx.source_address = addr;

	/*
	 * The whole setup runs locked, so an abort or timeout cannot run in
	 * between. dma_config() and dma_start() only program registers.
	 */
	ret = dma_config(config->dma_dev, config->dma_channel_tx, &dma_cfg_tx);
	if (ret) {
		goto unlock;
	}

	UARTFIFOEnable(config->reg);
	UARTFIFOLevelSet(config->reg, UART_FIFO_TX4_8, UART_FIFO_RX4_8);
	UARTDMADisable(config->reg, UART_DMA_TX);

	ret = dma_start(config->dma_dev, config->dma_channel_tx);
	if (ret) {
		dma_stop(config->dma_dev, config->dma_channel_tx);
		goto unlock;
	}

	data->tx_buf = buf;
	data->tx_len = len;
	data->tx_draining = false;
	data->tx_deadline = 0;
	uart_cc13xx_cc26xx_pm_lock_get(dev, UART_CC13XX_CC26XX_PM_LOCK_TX);

	if (timeout != SYS_FOREVER_US) {
		data->tx_deadline = k_uptime_ticks() + k_us_to_ticks_ceil64(MAX(timeout, 0));
		k_work_reschedule(&data->tx_timeout_work, K_USEC(timeout));
	}

	UARTDMAEnable(config->reg, UART_DMA_TX);

unlock:
	irq_unlock(key);
	return ret;
}

/*
 * Drop the bytes still queued in the TX FIFO and return how many. There is no
 * FIFO level register: with the transmitter stopped, the free_space space is found
 * by filling the FIFO, then it is flushed. The flush also clears the RX FIFO,
 * so it is skipped while that holds data to keep. The byte in the shift
 * register is already committed to the line. Called with IRQs locked.
 */
static size_t uart_cc13xx_cc26xx_tx_fifo_drop(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	size_t free_space = 0;

	if (!data->rx_discard_fifo && UARTCharsAvail(config->reg)) {
		return 0;
	}

	sys_clear_bits(config->reg + UART_O_CTL, UART_CTL_TXE);
	while (free_space < UART_CC13XX_TX_FIFO_DEPTH &&
	       !(sys_read32(config->reg + UART_O_FR) & UART_FR_TXFF)) {
		sys_write32(0, config->reg + UART_O_DR);
		free_space++;
	}
	UARTFIFODisable(config->reg);
	UARTFIFOEnable(config->reg);
	sys_set_bits(config->reg + UART_O_CTL, UART_CTL_TXE);

	return UART_CC13XX_TX_FIFO_DEPTH - free_space;
}

/* Stop the active transmission and report UART_TX_ABORTED */
static int uart_cc13xx_cc26xx_tx_halt(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	struct dma_status status;
	struct uart_event evt;
	unsigned int key;
	size_t dropped;
	size_t sent;

	key = irq_lock();

	if (data->tx_len == 0) {
		irq_unlock(key);
		return -EFAULT;
	}

	/* Stop TX DMA requests, else the UART IRQ keeps firing */
	UARTDMADisable(config->reg, UART_DMA_TX);
	UARTIntDisable(config->reg, UART_INT_EOT);
	dma_stop(config->dma_dev, config->dma_channel_tx);

	sent = data->tx_len;
	if (!data->tx_draining &&
	    dma_get_status(config->dma_dev, config->dma_channel_tx, &status) == 0) {
		sent -= status.pending_length;
	}
	/* Bytes moved by the DMA but still in the FIFO were not sent */
	dropped = uart_cc13xx_cc26xx_tx_fifo_drop(dev);
	sent -= MIN(sent, dropped);

	evt.type = UART_TX_ABORTED;
	evt.data.tx.buf = data->tx_buf;
	evt.data.tx.len = sent;

	data->tx_buf = NULL;
	data->tx_len = 0;
	data->tx_draining = false;
	data->tx_deadline = 0;

	/* Before the callback: it may start the next uart_tx() */
	uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_TX);

	if (data->async_callback) {
		data->async_callback(dev, &evt, data->async_user_data);
	}

	irq_unlock(key);
	return 0;
}

#if UART_CC13XX_ANY_INST_HAS_DMAS
static void uart_cc13xx_cc26xx_async_tx_timeout(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct uart_cc13xx_cc26xx_data *data =
		CONTAINER_OF(dwork, struct uart_cc13xx_cc26xx_data, tx_timeout_work);
	unsigned int key = irq_lock();
	int64_t now = k_uptime_ticks();

	/*
	 * This handler may belong to an earlier transmission: only abort the
	 * active one once its own deadline has passed. This includes the FIFO
	 * drain, which CTS can hold off.
	 */
	if (data->tx_len && data->tx_deadline) {
		if (now >= data->tx_deadline) {
			(void)uart_cc13xx_cc26xx_tx_halt(data->dev);
		} else {
			k_work_reschedule(&data->tx_timeout_work, K_TICKS(data->tx_deadline - now));
		}
	}

	irq_unlock(key);
}
#endif /* UART_CC13XX_ANY_INST_HAS_DMAS */

static int uart_cc13xx_cc26xx_async_tx_abort(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;

	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	k_work_cancel_delayable(&data->tx_timeout_work);

	return uart_cc13xx_cc26xx_tx_halt(dev);
}

/* The RX timeout interrupt never fires with DMA: poll the DMA progress */
#define UART_CC13XX_RX_POLL_MIN_US 1000

static inline int32_t uart_cc13xx_cc26xx_rx_poll_us(const struct uart_cc13xx_cc26xx_data *data)
{
	return MAX(data->rx_timeout / 10, UART_CC13XX_RX_POLL_MIN_US);
}

static void uart_cc13xx_cc26xx_rx_timeout_arm(struct uart_cc13xx_cc26xx_data *data)
{
	if (data->rx_timeout == SYS_FOREVER_US) {
		return;
	}

	data->rx_last_count = 0;
	data->rx_last_change = k_uptime_ticks();
	k_work_reschedule(&data->rx_timeout_work, K_USEC(uart_cc13xx_cc26xx_rx_poll_us(data)));
}

static int uart_cc13xx_cc26xx_async_rx_enable(const struct device *dev, uint8_t *buf, size_t len,
					      int32_t timeout)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	struct uart_event evt;
	unsigned int key;
	int ret;

	struct dma_block_config block_cfg_rx = {
		.source_address = config->reg,
		.dest_address = (uint32_t)buf,
		.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE,
		.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT,
		.block_size = len,
	};

	struct dma_config dma_cfg_rx = {
		.dma_slot = 0,
		.channel_direction = PERIPHERAL_TO_MEMORY,
		.block_count = 1,
		.head_block = &block_cfg_rx,
		.source_data_size = 1,
		.dest_data_size = 1,
		.source_burst_length = UART_CC13XX_BURST_LEN,
		.dest_burst_length = UART_CC13XX_BURST_LEN,
		.dma_callback = NULL,
		.user_data = NULL,
	};

	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	if (len == 0 || len > UART_CC13XX_DMA_MAX_LEN) {
		return -EINVAL;
	}

	key = irq_lock();

	if (data->rx_len) {
		ret = -EBUSY;
		goto unlock;
	}

	UARTFIFOEnable(config->reg);
	UARTFIFOLevelSet(config->reg, UART_FIFO_TX4_8, UART_FIFO_RX4_8);

	/* Drop stale data after rx_disable(), keep it after the buffers ran out */
	if (data->rx_discard_fifo) {
		data->rx_discard_fifo = false;
		while (UARTCharsAvail(config->reg)) {
			(void)UARTCharGetNonBlocking(config->reg);
		}
	}

	ret = dma_config(config->dma_dev, config->dma_channel_rx, &dma_cfg_rx);
	if (ret) {
		goto unlock;
	}

	UARTDMADisable(config->reg, UART_DMA_RX);

	ret = dma_start(config->dma_dev, config->dma_channel_rx);
	if (ret) {
		goto unlock;
	}

	uart_cc13xx_cc26xx_pm_lock_get(dev, UART_CC13XX_CC26XX_PM_LOCK_RX);

	/* Before RX_BUF_REQUEST: the callback may call rx_buf_rsp() */
	data->rx_buf = buf;
	data->rx_len = len;
	data->rx_processed_len = 0;
	data->rx_timeout = timeout;
	data->rx_session++;

	UARTRxErrorClear(config->reg);
	UARTIntClear(config->reg, UART_CC13XX_RX_ERR_INTS);
	UARTIntEnable(config->reg, UART_CC13XX_RX_ERR_INTS);

	UARTDMAEnable(config->reg, UART_DMA_RX);
	uart_cc13xx_cc26xx_rx_timeout_arm(data);

	if (data->async_callback) {
		evt.type = UART_RX_BUF_REQUEST;
		data->async_callback(dev, &evt, data->async_user_data);
	}

unlock:
	irq_unlock(key);
	return ret;
}

static int uart_cc13xx_cc26xx_async_rx_buf_rsp(const struct device *dev, uint8_t *buf, size_t len)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	unsigned int key;
	int ret = 0;

	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	/* Same limit as rx_enable(): one uDMA transfer */
	if (len == 0 || len > UART_CC13XX_DMA_MAX_LEN) {
		return -EINVAL;
	}

	key = irq_lock();

	if (data->rx_len == 0) {
		ret = -EACCES;
		goto unlock;
	}

	if (data->rx_next_len) {
		ret = -EBUSY;
		goto unlock;
	}

	data->rx_next_buf = buf;
	data->rx_next_len = len;

unlock:
	irq_unlock(key);
	return ret;
}

static void uart_cc13xx_cc26xx_notify_rx_processed(struct uart_cc13xx_cc26xx_data *data,
						   size_t processed)
{
	struct uart_event evt;

	if (!data->async_callback || data->rx_processed_len == processed) {
		return;
	}

	evt.type = UART_RX_RDY;
	evt.data.rx.buf = data->rx_buf;
	evt.data.rx.offset = data->rx_processed_len;
	evt.data.rx.len = processed - data->rx_processed_len;

	data->rx_processed_len = processed;

	data->async_callback(data->dev, &evt, data->async_user_data);
}

#if UART_CC13XX_ANY_INST_HAS_DMAS
static void uart_cc13xx_cc26xx_async_rx_timeout(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct uart_cc13xx_cc26xx_data *data =
		CONTAINER_OF(dwork, struct uart_cc13xx_cc26xx_data, rx_timeout_work);
	const struct uart_cc13xx_cc26xx_config *config = data->dev->config;
	struct dma_status status;
	uint32_t session;
	size_t count;
	unsigned int key;

	key = irq_lock();
	session = data->rx_session;

	if (data->rx_len == 0 ||
	    dma_get_status(config->dma_dev, config->dma_channel_rx, &status) != 0) {
		goto unlock;
	}

	count = data->rx_len - status.pending_length;

	if (count != data->rx_last_count) {
		/* Data arrived within the last poll interval: count half of it */
		data->rx_last_count = count;
		data->rx_last_change =
			k_uptime_ticks() -
			k_us_to_ticks_floor64(uart_cc13xx_cc26xx_rx_poll_us(data) / 2);
	} else if (count > data->rx_processed_len &&
		   k_ticks_to_us_floor64(k_uptime_ticks() - data->rx_last_change) >=
			   (uint64_t)data->rx_timeout) {
		uart_cc13xx_cc26xx_notify_rx_processed(data, count);
		/* The callback stopped or restarted RX: that armed its own poll */
		if (data->rx_session != session) {
			goto unlock;
		}
	}

	k_work_reschedule(&data->rx_timeout_work, K_USEC(uart_cc13xx_cc26xx_rx_poll_us(data)));

unlock:
	irq_unlock(key);
}
#endif /* UART_CC13XX_ANY_INST_HAS_DMAS */

static int uart_cc13xx_cc26xx_async_rx_disable(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	unsigned int key;
	int ret = 0;

	if (config->dma_dev == NULL) {
		return -ENOTSUP;
	}

	key = irq_lock();

	if (data->rx_len == 0) {
		ret = -EFAULT;
	} else {
		uart_cc13xx_cc26xx_rx_stop(dev);
	}

	irq_unlock(key);
	return ret;
}

/* Bytes received so far into the active buffer. Called with IRQs locked. */
static size_t uart_cc13xx_cc26xx_rx_count(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	struct dma_status status;

	if (sys_read32(UDMA0_BASE + UDMA_O_REQDONE) & BIT(config->dma_channel_rx)) {
		return data->rx_len;
	}
	if (dma_get_status(config->dma_dev, config->dma_channel_rx, &status) == 0 &&
	    status.pending_length) {
		return data->rx_len - status.pending_length;
	}
	return 0;
}

/*
 * Stop reception and report RX_RDY, RX_BUF_RELEASED and RX_DISABLED.
 * Called with IRQs locked. All state is cleared before the callbacks run, so
 * a callback can safely call rx_disable() or rx_enable(). Each buffer is
 * released exactly once.
 */
static void uart_cc13xx_cc26xx_rx_stop(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	struct uart_event evt;
	uint8_t *buf = data->rx_buf;
	uint8_t *next_buf = data->rx_next_len ? data->rx_next_buf : NULL;
	size_t offset = data->rx_processed_len;
	size_t count;

	if (data->rx_len == 0) {
		return;
	}

	data->rx_discard_fifo = true;

	/* Take over a latched completion so the ISR does not report it again */
	k_work_cancel_delayable(&data->rx_timeout_work);
	UARTIntDisable(config->reg, UART_CC13XX_RX_ERR_INTS);
	UARTDMADisable(config->reg, UART_DMA_RX);
	dma_stop(config->dma_dev, config->dma_channel_rx);
	count = uart_cc13xx_cc26xx_rx_count(dev);
	sys_write32(BIT(config->dma_channel_rx), UDMA0_BASE + UDMA_O_REQDONE);

	data->rx_buf = NULL;
	data->rx_len = 0;
	data->rx_processed_len = 0;
	data->rx_next_buf = NULL;
	data->rx_next_len = 0;
	data->rx_session++;

	uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_RX);

	if (!data->async_callback) {
		return;
	}

	if (count > offset) {
		evt.type = UART_RX_RDY;
		evt.data.rx.buf = buf;
		evt.data.rx.offset = offset;
		evt.data.rx.len = count - offset;
		data->async_callback(dev, &evt, data->async_user_data);
	}

	evt.type = UART_RX_BUF_RELEASED;
	evt.data.rx_buf.buf = buf;
	data->async_callback(dev, &evt, data->async_user_data);

	if (next_buf) {
		evt.type = UART_RX_BUF_RELEASED;
		evt.data.rx_buf.buf = next_buf;
		data->async_callback(dev, &evt, data->async_user_data);
	}

	evt.type = UART_RX_DISABLED;
	data->async_callback(dev, &evt, data->async_user_data);
}

#endif /* CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN */

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
/* The drained transmission is complete: report UART_TX_DONE. IRQs locked. */
static void uart_cc13xx_cc26xx_tx_done(const struct device *dev)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	struct uart_event evt = {
		.type = UART_TX_DONE,
		.data.tx.buf = data->tx_buf,
		.data.tx.len = data->tx_len,
	};

	UARTIntDisable(config->reg, UART_INT_EOT);
	(void)k_work_cancel_delayable(&data->tx_timeout_work);

	data->tx_buf = NULL;
	data->tx_len = 0;
	data->tx_draining = false;
	data->tx_deadline = 0;

	/* Before the callback: it may start the next uart_tx() */
	uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_TX);

	if (data->async_callback) {
		data->async_callback(dev, &evt, data->async_user_data);
	}
}
#endif /* CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN */

#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)

static void uart_cc13xx_cc26xx_isr(const struct device *dev)
{
	struct uart_cc13xx_cc26xx_data *data = dev->data;

#ifdef CONFIG_UART_INTERRUPT_DRIVEN
	if (data->callback) {
		data->callback(dev, data->user_data);
	}
#endif

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	struct uart_event evt;
	unsigned int key;

	if (config->dma_dev == NULL) {
		return;
	}

	uint32_t err_ints = UARTIntStatus(config->reg, true) & UART_CC13XX_RX_ERR_INTS;

	if (err_ints) {
		UARTIntClear(config->reg, err_ints);
		key = irq_lock();
		if (data->rx_len) {
			uint8_t *buf = data->rx_buf;
			uint32_t session = data->rx_session;
			size_t count;

			/* Freeze RX: the stopped event and the final RX_RDY then agree */
			UARTDMADisable(config->reg, UART_DMA_RX);
			dma_stop(config->dma_dev, config->dma_channel_rx);
			count = uart_cc13xx_cc26xx_rx_count(dev);

			evt.type = UART_RX_STOPPED;
			evt.data.rx_stop.reason =
				(err_ints & UART_INT_OE ? UART_ERROR_OVERRUN : 0) |
				(err_ints & UART_INT_PE ? UART_ERROR_PARITY : 0) |
				(err_ints & UART_INT_FE ? UART_ERROR_FRAMING : 0) |
				(err_ints & UART_INT_BE ? UART_BREAK : 0);
			/* Data received since the last UART_RX_RDY */
			evt.data.rx_stop.data.buf = buf;
			evt.data.rx_stop.data.offset = data->rx_processed_len;
			evt.data.rx_stop.data.len =
				count > data->rx_processed_len ? count - data->rx_processed_len : 0;
			if (data->async_callback) {
				data->async_callback(dev, &evt, data->async_user_data);
			}
			/* The callback may already have stopped or restarted RX */
			if (data->rx_session == session) {
				uart_cc13xx_cc26xx_rx_stop(dev);
			}
		}
		UARTRxErrorClear(config->reg);
		irq_unlock(key);
	}

	/* DMA completion is signalled on the UART IRQ: check uDMA REQDONE */
	uint32_t reqdone = sys_read32(UDMA0_BASE + UDMA_O_REQDONE);

	if (reqdone & BIT(config->dma_channel_tx)) {
		key = irq_lock();

		/* Disable the TX DMA request first, else REQDONE is set again at once */
		UARTDMADisable(config->reg, UART_DMA_TX);
		sys_write32(BIT(config->dma_channel_tx), UDMA0_BASE + UDMA_O_REQDONE);

		if (data->tx_len && !data->tx_draining) {
			/*
			 * The last bytes are still in the FIFO: wait for EOT before
			 * reporting TX_DONE. The line may already be idle (EOT only
			 * fires on the transition), so check BUSY after enabling it.
			 * The timeout stays armed: CTS can hold off the drain.
			 */
			data->tx_draining = true;
			UARTIntEnable(config->reg, UART_INT_EOT);
			if (!UARTBusy(config->reg)) {
				uart_cc13xx_cc26xx_tx_done(dev);
			}
		}

		irq_unlock(key);
	}

	/* UART line idle after a TX DMA: the transmission is really done */
	if (UARTIntStatus(config->reg, true) & UART_INT_EOT) {
		key = irq_lock();
		UARTIntClear(config->reg, UART_INT_EOT);
		if (data->tx_draining && !UARTBusy(config->reg)) {
			uart_cc13xx_cc26xx_tx_done(dev);
		}
		irq_unlock(key);
	}

	if (reqdone & BIT(config->dma_channel_rx)) {
		sys_write32(BIT(config->dma_channel_rx), UDMA0_BASE + UDMA_O_REQDONE);

		key = irq_lock();

		struct dma_status rx_status;
		uint8_t *buf = data->rx_buf;
		uint32_t session = data->rx_session;
		int ret;

		if (data->rx_len == 0) {
			/* No reception active: disarm RX DMA, else the ISR re-enters */
			UARTDMADisable(config->reg, UART_DMA_RX);
			irq_unlock(key);
			return;
		}

		/* Stale REQDONE: the DMA still has data to move */
		if (dma_get_status(config->dma_dev, config->dma_channel_rx, &rx_status) == 0 &&
		    rx_status.pending_length != 0) {
			irq_unlock(key);
			return;
		}

		k_work_cancel_delayable(&data->rx_timeout_work);

		uart_cc13xx_cc26xx_notify_rx_processed(data, data->rx_len);

		/*
		 * The RX_RDY callback may have stopped RX, or restarted it, even with
		 * the same buffer: nothing left to do for this session.
		 */
		if (data->rx_session != session) {
			irq_unlock(key);
			return;
		}

		if (data->rx_next_len == 0) {
			/* No next buffer: reception ends here */
			UARTDMADisable(config->reg, UART_DMA_RX);
			UARTIntDisable(config->reg, UART_CC13XX_RX_ERR_INTS);

			data->rx_buf = NULL;
			data->rx_len = 0;
			data->rx_processed_len = 0;
			data->rx_session++;

			/* Before the callbacks, which may call rx_enable() */
			uart_cc13xx_cc26xx_pm_lock_put(dev, UART_CC13XX_CC26XX_PM_LOCK_RX);

			if (data->async_callback) {
				evt.type = UART_RX_BUF_RELEASED;
				evt.data.rx_buf.buf = buf;
				data->async_callback(dev, &evt, data->async_user_data);

				evt.type = UART_RX_DISABLED;
				data->async_callback(dev, &evt, data->async_user_data);
			}
		} else {
			data->rx_buf = data->rx_next_buf;
			data->rx_len = data->rx_next_len;
			data->rx_next_buf = NULL;
			data->rx_next_len = 0;
			data->rx_processed_len = 0;

			ret = dma_reload(config->dma_dev, config->dma_channel_rx, config->reg,
					 (uint32_t)data->rx_buf, data->rx_len);
			if (ret == 0) {
				ret = dma_start(config->dma_dev, config->dma_channel_rx);
			}

			if (data->async_callback) {
				evt.type = UART_RX_BUF_RELEASED;
				evt.data.rx_buf.buf = buf;
				data->async_callback(dev, &evt, data->async_user_data);
			}

			if (data->rx_session != session) {
				/* The RX_BUF_RELEASED callback stopped or restarted RX */
			} else if (ret) {
				/* Next buffer could not be armed: stop, releasing it */
				uart_cc13xx_cc26xx_rx_stop(dev);
			} else {
				uart_cc13xx_cc26xx_rx_timeout_arm(data);

				if (data->async_callback) {
					evt.type = UART_RX_BUF_REQUEST;
					data->async_callback(dev, &evt, data->async_user_data);
				}
			}
		}

		irq_unlock(key);
	}
#endif /* CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN */
}

#endif /* CONFIG_UART_INTERRUPT_DRIVEN || CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN */

static DEVICE_API(uart, uart_cc13xx_cc26xx_driver_api) = {
	.poll_in = uart_cc13xx_cc26xx_poll_in,
	.poll_out = uart_cc13xx_cc26xx_poll_out,
	.err_check = uart_cc13xx_cc26xx_err_check,
#ifdef CONFIG_UART_USE_RUNTIME_CONFIGURE
	.configure = uart_cc13xx_cc26xx_configure,
	.config_get = uart_cc13xx_cc26xx_config_get,
#endif
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
	.fifo_fill = uart_cc13xx_cc26xx_fifo_fill,
	.fifo_read = uart_cc13xx_cc26xx_fifo_read,
	.irq_tx_enable = uart_cc13xx_cc26xx_irq_tx_enable,
	.irq_tx_disable = uart_cc13xx_cc26xx_irq_tx_disable,
	.irq_tx_ready = uart_cc13xx_cc26xx_irq_tx_ready,
	.irq_rx_enable = uart_cc13xx_cc26xx_irq_rx_enable,
	.irq_rx_disable = uart_cc13xx_cc26xx_irq_rx_disable,
	.irq_tx_complete = uart_cc13xx_cc26xx_irq_tx_complete,
	.irq_rx_ready = uart_cc13xx_cc26xx_irq_rx_ready,
	.irq_err_enable = uart_cc13xx_cc26xx_irq_err_enable,
	.irq_err_disable = uart_cc13xx_cc26xx_irq_err_disable,
	.irq_is_pending = uart_cc13xx_cc26xx_irq_is_pending,
	.irq_update = uart_cc13xx_cc26xx_irq_update,
	.irq_callback_set = uart_cc13xx_cc26xx_irq_callback_set,
#endif
#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
	.callback_set = uart_cc13xx_cc26xx_async_callback_set,
	.tx = uart_cc13xx_cc26xx_async_tx,
	.tx_abort = uart_cc13xx_cc26xx_async_tx_abort,
	.rx_enable = uart_cc13xx_cc26xx_async_rx_enable,
	.rx_buf_rsp = uart_cc13xx_cc26xx_async_rx_buf_rsp,
	.rx_disable = uart_cc13xx_cc26xx_async_rx_disable,
#endif
};

#ifdef CONFIG_PM_DEVICE
static int uart_cc13xx_cc26xx_pm_action(const struct device *dev, enum pm_device_action action)
{
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		UARTDisable(config->reg);
		uart_cc13xx_cc26xx_power_off(config);
		return 0;
	case PM_DEVICE_ACTION_RESUME: {
		int ret;

		uart_cc13xx_cc26xx_power_on(config);
		/* State is still SUSPENDED here */
		ret = uart_cc13xx_cc26xx_apply_config(dev);

		/* Drop data from before the suspend */
		while (UARTCharsAvail(config->reg)) {
			(void)UARTCharGetNonBlocking(config->reg);
		}
		return ret;
	}
	default:
		return -ENOTSUP;
	}
}
#endif

#ifdef CONFIG_PM
/* Standby wakeup: the UART registers are lost, restore them if active */
static int uart_cc13xx_cc26xx_post_notify(unsigned int event_type, uintptr_t event_arg,
					  uintptr_t client_arg)
{
	const struct device *dev = (const struct device *)client_arg;

	ARG_UNUSED(event_arg);

	if (event_type == PowerCC26XX_AWAKE_STANDBY && uart_cc13xx_cc26xx_is_active(dev)) {
		if (uart_cc13xx_cc26xx_apply_config(dev) != 0) {
			return Power_NOTIFYERROR;
		}
	}

	return Power_NOTIFYDONE;
}
#endif /* CONFIG_PM */

#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
#define UART_CC13XX_CC26XX_IRQ_CFG(n)                                                              \
	do {                                                                                       \
		IRQ_CONNECT(DT_INST_IRQN(n), DT_INST_IRQ(n, priority), uart_cc13xx_cc26xx_isr,     \
			    DEVICE_DT_INST_GET(n), 0);                                             \
		irq_enable(DT_INST_IRQN(n));                                                       \
	} while (false)
#define UART_CC13XX_CC26XX_IRQ_INIT(n) .irq = DT_INST_IRQN(n),
#else
#define UART_CC13XX_CC26XX_IRQ_CFG(n)
#define UART_CC13XX_CC26XX_IRQ_INIT(n)
#endif

#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
#define UART_CC13XX_CC26XX_SHARED_INT_FIELDS .callback = NULL, .user_data = NULL,
#else
#define UART_CC13XX_CC26XX_SHARED_INT_FIELDS
#endif

#ifdef CONFIG_UART_INTERRUPT_DRIVEN
#define UART_CC13XX_CC26XX_IRQ_DATA .tx_irq_enabled = false,
#else
#define UART_CC13XX_CC26XX_IRQ_DATA
#endif

#ifdef CONFIG_PM
#define UART_CC13XX_CC26XX_POWER_RES_INIT(n) .power_res_id = UART_CC13XX_POWER_RES_ID(n),
#else
#define UART_CC13XX_CC26XX_POWER_RES_INIT(n)
#endif

#ifdef CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN
#define UART_CC13XX_CC26XX_DMA_CONFIG(n)                                                           \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(n, dmas), (                                             \
		.dma_dev        = UART_CC13XX_DT_INST_DMA_CTLR(n, rx),                            \
		.dma_channel_tx = UART_CC13XX_DT_INST_DMA_CHANNEL(n, tx),                         \
		.dma_channel_rx = UART_CC13XX_DT_INST_DMA_CHANNEL(n, rx),                         \
	), ())
#define UART_CC13XX_CC26XX_DMA_DATA .async_callback = NULL, .async_user_data = NULL,
#else
#define UART_CC13XX_CC26XX_DMA_CONFIG(n)
#define UART_CC13XX_CC26XX_DMA_DATA
#endif

static int uart_cc13xx_cc26xx_init_common(const struct device *dev)
{
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	const struct uart_cc13xx_cc26xx_config *config = dev->config;
	int ret;

	uart_cc13xx_cc26xx_power_on(config);
#ifdef CONFIG_PM
	Power_registerNotify(&data->post_notify, PowerCC26XX_AWAKE_STANDBY,
			     uart_cc13xx_cc26xx_post_notify, (uintptr_t)dev);
#endif

	ret = pinctrl_apply_state(data->pcfg, PINCTRL_STATE_DEFAULT);
	if (ret) {
		return ret;
	}

	ret = uart_cc13xx_cc26xx_apply_config(dev);
	if (ret) {
		return ret;
	}

#if defined(CONFIG_UART_INTERRUPT_DRIVEN) || defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN)
	UARTIntClear(config->reg, UART_INT_RX | UART_INT_RT);
#endif

	return 0;
}

#if defined(CONFIG_UART_CC13XX_CC26XX_DMA_DRIVEN) && UART_CC13XX_ANY_INST_HAS_DMAS
static int uart_cc13xx_cc26xx_init_dma(const struct device *dev)
{
	struct uart_cc13xx_cc26xx_data *data = dev->data;
	const struct uart_cc13xx_cc26xx_config *config = dev->config;

	if (!device_is_ready(config->dma_dev)) {
		return -ENODEV;
	}

	k_work_init_delayable(&data->tx_timeout_work, uart_cc13xx_cc26xx_async_tx_timeout);
	k_work_init_delayable(&data->rx_timeout_work, uart_cc13xx_cc26xx_async_rx_timeout);
	data->dev = dev;
	data->rx_discard_fifo = true;

	return 0;
}

#define UART_CC13XX_CC26XX_INIT_DMA(n)                                                             \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(n, dmas), (ret = uart_cc13xx_cc26xx_init_dma(dev);), ())
#else
#define UART_CC13XX_CC26XX_INIT_DMA(n)
#endif

#define UART_CC13XX_CC26XX_INIT(n)                                                                 \
	UART_CC13XX_CHECK_BASE(n)                                                                  \
	PINCTRL_DT_INST_DEFINE(n);                                                                 \
	PM_DEVICE_DT_INST_DEFINE(n, uart_cc13xx_cc26xx_pm_action);                                 \
                                                                                                   \
	static int uart_cc13xx_cc26xx_init_##n(const struct device *dev)                           \
	{                                                                                          \
		int ret = uart_cc13xx_cc26xx_init_common(dev);                                     \
                                                                                                   \
		if (ret) {                                                                         \
			return ret;                                                                \
		}                                                                                  \
                                                                                                   \
		UART_CC13XX_CC26XX_IRQ_CFG(n);                                                     \
		UART_CC13XX_CC26XX_INIT_DMA(n)                                                     \
                                                                                                   \
		return ret;                                                                        \
	}                                                                                          \
                                                                                                   \
	static const struct uart_cc13xx_cc26xx_config uart_cc13xx_cc26xx_config_##n = {            \
		.reg = DT_INST_REG_ADDR(n),                                                        \
		.sys_clk_freq = DT_INST_PROP_BY_PHANDLE(n, clocks, clock_frequency),               \
		.prcm_domain = UART_CC13XX_IS_UART0(n) ? PRCM_DOMAIN_SERIAL : PRCM_DOMAIN_PERIPH,  \
		.prcm_periph = UART_CC13XX_PRCM_PERIPH(n),                                         \
		UART_CC13XX_CC26XX_POWER_RES_INIT(n) UART_CC13XX_CC26XX_IRQ_INIT(n)                \
			UART_CC13XX_CC26XX_DMA_CONFIG(n)};                                         \
                                                                                                   \
	static struct uart_cc13xx_cc26xx_data uart_cc13xx_cc26xx_data_##n = {                      \
		.uart_config =                                                                     \
			{                                                                          \
				.baudrate = DT_INST_PROP(n, current_speed),                        \
				.parity = DT_INST_ENUM_IDX_OR(n, parity, UART_CFG_PARITY_NONE),    \
				.stop_bits =                                                       \
					DT_INST_ENUM_IDX_OR(n, stop_bits, UART_CFG_STOP_BITS_1),   \
				.data_bits =                                                       \
					DT_INST_ENUM_IDX_OR(n, data_bits, UART_CFG_DATA_BITS_8),   \
				.flow_ctrl = DT_INST_PROP(n, hw_flow_control)                      \
						     ? UART_CFG_FLOW_CTRL_RTS_CTS                  \
						     : UART_CFG_FLOW_CTRL_NONE,                    \
			},                                                                         \
		.pcfg = PINCTRL_DT_INST_DEV_CONFIG_GET(n),                                         \
		UART_CC13XX_CC26XX_SHARED_INT_FIELDS UART_CC13XX_CC26XX_IRQ_DATA                   \
			UART_CC13XX_CC26XX_DMA_DATA};                                              \
                                                                                                   \
	DEVICE_DT_INST_DEFINE(n, uart_cc13xx_cc26xx_init_##n, PM_DEVICE_DT_INST_GET(n),            \
			      &uart_cc13xx_cc26xx_data_##n, &uart_cc13xx_cc26xx_config_##n,        \
			      PRE_KERNEL_1, CONFIG_SERIAL_INIT_PRIORITY,                           \
			      &uart_cc13xx_cc26xx_driver_api)

DT_INST_FOREACH_STATUS_OKAY(UART_CC13XX_CC26XX_INIT)
