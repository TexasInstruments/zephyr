/*
 * Copyright (c) 2019 Brett Witherspoon
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc13xx_cc26xx_gpio

#include <zephyr/types.h>
#include <zephyr/device.h>
#include <zephyr/irq.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_utils.h>
#include <zephyr/dt-bindings/gpio/ti-cc13xx-cc26xx-gpio.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/__assert.h>
#include <errno.h>

#include <driverlib/gpio.h>
#include <driverlib/ioc.h>
#include <driverlib/prcm.h>
#include <inc/hw_aon_event.h>

#ifdef CONFIG_PM
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26XX.h>
#include <ti/drivers/power/PowerCC26X2.h>
#endif

/* bits 16-18 in iocfg registers correspond to interrupt settings */
#define IOCFG_INT_MASK    0x00070000

/* the rest are for general (non-interrupt) config */
#define IOCFG_GEN_MASK    (~IOCFG_INT_MASK)

struct gpio_cc13xx_cc26xx_config {
	struct gpio_driver_config common;
};

struct gpio_cc13xx_cc26xx_data {
	/* gpio_driver_data needs to be first */
	struct gpio_driver_data common;
	sys_slist_t callbacks;
};

static int gpio_cc13xx_cc26xx_pin_configure(const struct device *port, gpio_pin_t pin,
					    gpio_flags_t flags)
{
	__ASSERT_NO_MSG(pin < NUM_IO_MAX);

	/* The pad has separate input and output enables: both may be set */
	if ((flags & (GPIO_INPUT | GPIO_OUTPUT)) == 0) {
		/* disconnected */
		IOCPortConfigureSet(pin, IOC_PORT_GPIO, IOC_NO_IOPULL);
		GPIO_setOutputEnableDio(pin, GPIO_OUTPUT_DISABLE);
		return 0;
	}

	uint32_t config = IOCPortConfigureGet(pin) & IOCFG_INT_MASK;

	config |= IOC_SLEW_DISABLE | IOC_NO_WAKE_UP;

	config |= (flags & CC13XX_CC26XX_GPIO_DEBOUNCE) ? IOC_HYST_ENABLE : IOC_HYST_DISABLE;

	switch (flags & CC13XX_CC26XX_GPIO_DS_MASK) {
	case CC13XX_CC26XX_GPIO_DS_DFLT:
		config |= IOC_CURRENT_2MA | IOC_STRENGTH_AUTO;
		break;
	case CC13XX_CC26XX_GPIO_DS_ALT:
		/*
		 * Not all GPIO support 8ma, but setting that bit will use the
		 * highest supported drive strength.
		 */
		config |= IOC_CURRENT_8MA | IOC_STRENGTH_MAX;
		break;
	default:
		return -ENOTSUP;
	}

	if (flags & GPIO_INPUT) {
		config |= IOC_INPUT_ENABLE;
	} else {
		config |= IOC_INPUT_DISABLE;
	}

	if (!(flags & GPIO_SINGLE_ENDED)) {
		config |= IOC_IOMODE_NORMAL;
	} else if (flags & GPIO_LINE_OPEN_DRAIN) {
		config |= IOC_IOMODE_OPEN_DRAIN_NORMAL;
	} else {
		config |= IOC_IOMODE_OPEN_SRC_NORMAL;
	}

	switch (flags & (GPIO_PULL_UP | GPIO_PULL_DOWN)) {
	case 0:
		config |= IOC_NO_IOPULL;
		break;
	case GPIO_PULL_UP:
		config |= IOC_IOPULL_UP;
		break;
	case GPIO_PULL_DOWN:
		config |= IOC_IOPULL_DOWN;
		break;
	default: /* invalid: both pull-up and pull-down */
		return -EINVAL;
	}

	IOCPortConfigureSet(pin, IOC_PORT_GPIO, config);

	if (flags & GPIO_OUTPUT) {
		if (flags & GPIO_OUTPUT_INIT_HIGH) {
			GPIO_setDio(pin);
		} else if (flags & GPIO_OUTPUT_INIT_LOW) {
			GPIO_clearDio(pin);
		}
		GPIO_setOutputEnableDio(pin, GPIO_OUTPUT_ENABLE);
	} else {
		GPIO_setOutputEnableDio(pin, GPIO_OUTPUT_DISABLE);
	}

	return 0;
}

#ifdef CONFIG_GPIO_GET_CONFIG
static int gpio_cc13xx_cc26xx_get_config(const struct device *port, gpio_pin_t pin,
					 gpio_flags_t *flags)
{
	uint32_t config;
	gpio_flags_t out_flags = 0;

	if (pin >= NUM_IO_MAX) {
		return -EINVAL;
	}

	config = IOCPortConfigureGet(pin);

	if (config & IOC_INPUT_ENABLE) {
		out_flags |= GPIO_INPUT;
	}

	if (GPIO_getOutputEnableDio(pin) == GPIO_OUTPUT_ENABLE) {
		out_flags |= GPIO_OUTPUT;
		/* DOUT holds the driven level, DIN the pad level */
		if (HWREG(GPIO_BASE + GPIO_O_DOUT31_0) & BIT(pin)) {
			out_flags |= GPIO_OUTPUT_INIT_HIGH;
		} else {
			out_flags |= GPIO_OUTPUT_INIT_LOW;
		}
	}

	switch (config & IOC_IOCFG0_IOMODE_M) {
	case IOC_IOMODE_OPEN_DRAIN_NORMAL:
		out_flags |= GPIO_OPEN_DRAIN;
		break;
	case IOC_IOMODE_OPEN_SRC_NORMAL:
		out_flags |= GPIO_OPEN_SOURCE;
		break;
	default:
		break;
	}

	switch (config & IOC_IOPULL_M) {
	case IOC_IOPULL_UP:
		out_flags |= GPIO_PULL_UP;
		break;
	case IOC_IOPULL_DOWN:
		out_flags |= GPIO_PULL_DOWN;
		break;
	default:
		break;
	}

	*flags = out_flags;
	return 0;
}
#endif /* CONFIG_GPIO_GET_CONFIG */

/*
 * The Zephyr GPIO port is 32 bits wide, so the port operations only touch the
 * 31_0 registers, which exist on every device. DIO 32-47 (CC13x4) are not
 * reachable through the port API.
 */
static int gpio_cc13xx_cc26xx_port_get_raw(const struct device *port, uint32_t *value)
{
	*value = HWREG(GPIO_BASE + GPIO_O_DIN31_0);
	return 0;
}

static int gpio_cc13xx_cc26xx_port_set_masked_raw(const struct device *port, uint32_t mask,
						  uint32_t value)
{
	HWREG(GPIO_BASE + GPIO_O_DOUTSET31_0) = mask & value;
	HWREG(GPIO_BASE + GPIO_O_DOUTCLR31_0) = mask & ~value;
	return 0;
}

static int gpio_cc13xx_cc26xx_port_set_bits_raw(const struct device *port, uint32_t mask)
{
	HWREG(GPIO_BASE + GPIO_O_DOUTSET31_0) = mask;
	return 0;
}

static int gpio_cc13xx_cc26xx_port_clear_bits_raw(const struct device *port, uint32_t mask)
{
	HWREG(GPIO_BASE + GPIO_O_DOUTCLR31_0) = mask;
	return 0;
}

static int gpio_cc13xx_cc26xx_port_toggle_bits(const struct device *port, uint32_t mask)
{
	HWREG(GPIO_BASE + GPIO_O_DOUTTGL31_0) = mask;
	return 0;
}

static int gpio_cc13xx_cc26xx_pin_interrupt_configure(const struct device *port, gpio_pin_t pin,
						      enum gpio_int_mode mode,
						      enum gpio_int_trig trig)
{
	uint32_t config = 0;

	if (mode != GPIO_INT_MODE_DISABLED) {
		if (mode == GPIO_INT_MODE_EDGE) {
			if (trig == GPIO_INT_TRIG_BOTH) {
				config |= IOC_BOTH_EDGES;
			} else if (trig == GPIO_INT_TRIG_HIGH) {
				config |= IOC_RISING_EDGE;
			} else { /* GPIO_INT_TRIG_LOW */
				config |= IOC_FALLING_EDGE;
			}
		} else {
			return -ENOTSUP;
		}

		config |= IOC_INT_ENABLE;
	} else {
		config |= IOC_INT_DISABLE | IOC_NO_EDGE;
	}

	config |= IOCPortConfigureGet(pin) & IOCFG_GEN_MASK;
	IOCPortConfigureSet(pin, IOC_PORT_GPIO, config);

	return 0;
}

static int gpio_cc13xx_cc26xx_manage_callback(const struct device *port,
					      struct gpio_callback *callback, bool set)
{
	struct gpio_cc13xx_cc26xx_data *data = port->data;

	return gpio_manage_callback(&data->callbacks, callback, set);
}

static uint32_t gpio_cc13xx_cc26xx_get_pending_int(const struct device *dev)
{
	return HWREG(GPIO_BASE + GPIO_O_EVFLAGS31_0);
}

static void gpio_cc13xx_cc26xx_isr(const struct device *dev)
{
	struct gpio_cc13xx_cc26xx_data *data = dev->data;
	uint32_t status = HWREG(GPIO_BASE + GPIO_O_EVFLAGS31_0);

	HWREG(GPIO_BASE + GPIO_O_EVFLAGS31_0) = status;

#ifdef GPIO_O_EVFLAGS47_32
	/*
	 * Events on DIO 32-47 are not reported through the port API, but they
	 * must be cleared or they will re-fire immediately, causing an infinite
	 * interrupt loop.
	 */
	HWREG(GPIO_BASE + GPIO_O_EVFLAGS47_32) = HWREG(GPIO_BASE + GPIO_O_EVFLAGS47_32);
#endif

	gpio_fire_callbacks(&data->callbacks, dev, status);
}

#ifdef CONFIG_GPIO_GET_DIRECTION
static int gpio_cc13xx_cc26xx_port_get_direction(const struct device *dev, gpio_port_pins_t map,
						 gpio_port_pins_t *inputs,
						 gpio_port_pins_t *outputs)
{
	const struct gpio_driver_config *cfg = dev->config;
	gpio_port_pins_t ip = 0, op = 0;

	map &= cfg->port_pin_mask;

	for (int i = 0; i < 32; i++) {
		if (!(map & BIT(i))) {
			continue;
		}
		uint32_t pin_cfg = IOCPortConfigureGet(i);

		if (pin_cfg & IOC_INPUT_ENABLE) {
			ip |= BIT(i);
		}
		if (GPIO_getOutputEnableDio(i) == GPIO_OUTPUT_ENABLE) {
			op |= BIT(i);
		}
	}

	if (inputs) {
		*inputs = ip;
	}
	if (outputs) {
		*outputs = op;
	}
	return 0;
}
#endif /* CONFIG_GPIO_GET_DIRECTION */

#ifdef CONFIG_PM_DEVICE
static int gpio_cc13xx_cc26xx_pm_action(const struct device *dev, enum pm_device_action action)
{
	switch (action) {
	case PM_DEVICE_ACTION_RESUME:
		break;
	case PM_DEVICE_ACTION_SUSPEND:
		break;
	default:
		return -ENOTSUP;
	}
	return 0;
}
#endif /* CONFIG_PM_DEVICE */

static int gpio_cc13xx_cc26xx_init(const struct device *dev)
{
#ifdef CONFIG_PM
	/* Set dependency on gpio resource to turn on power domains */
	Power_setDependency(PowerCC26XX_PERIPH_GPIO);
#else
	/* Enable peripheral power domain */
	PRCMPowerDomainOn(PRCM_DOMAIN_PERIPH);

	/* Enable GPIO peripheral */
	PRCMPeripheralRunEnable(PRCM_PERIPH_GPIO);

	/* Load PRCM settings */
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
		continue;
	}
#endif

	/* Enable GPIO edge events as MCU wakeup source */
	HWREG(AON_EVENT_BASE + AON_EVENT_O_MCUWUSEL) =
		(HWREG(AON_EVENT_BASE + AON_EVENT_O_MCUWUSEL) & (~AON_EVENT_MCUWUSEL_WU1_EV_M)) |
		AON_EVENT_MCUWUSEL_WU1_EV_PAD;

	IRQ_CONNECT(DT_INST_IRQN(0), DT_INST_IRQ(0, priority), gpio_cc13xx_cc26xx_isr,
		    DEVICE_DT_INST_GET(0), 0);
	irq_enable(DT_INST_IRQN(0));

	/* Peripheral should not be accessed until power domain is on. */
	while (PRCMPowerDomainsAllOn(PRCM_DOMAIN_PERIPH) != PRCM_DOMAIN_POWER_ON) {
		continue;
	}

	return 0;
}

static DEVICE_API(gpio, gpio_cc13xx_cc26xx_driver_api) = {
	.pin_configure = gpio_cc13xx_cc26xx_pin_configure,
	.port_get_raw = gpio_cc13xx_cc26xx_port_get_raw,
	.port_set_masked_raw = gpio_cc13xx_cc26xx_port_set_masked_raw,
	.port_set_bits_raw = gpio_cc13xx_cc26xx_port_set_bits_raw,
	.port_clear_bits_raw = gpio_cc13xx_cc26xx_port_clear_bits_raw,
	.port_toggle_bits = gpio_cc13xx_cc26xx_port_toggle_bits,
	.pin_interrupt_configure = gpio_cc13xx_cc26xx_pin_interrupt_configure,
	.manage_callback = gpio_cc13xx_cc26xx_manage_callback,
	.get_pending_int = gpio_cc13xx_cc26xx_get_pending_int,
#ifdef CONFIG_GPIO_GET_CONFIG
	.pin_get_config = gpio_cc13xx_cc26xx_get_config,
#endif
#ifdef CONFIG_GPIO_GET_DIRECTION
	.port_get_direction = gpio_cc13xx_cc26xx_port_get_direction,
#endif
};

static const struct gpio_cc13xx_cc26xx_config gpio_cc13xx_cc26xx_config_0 = {
	.common.port_pin_mask = GPIO_PORT_PIN_MASK_FROM_DT_INST(0),
};

static struct gpio_cc13xx_cc26xx_data gpio_cc13xx_cc26xx_data_0;

PM_DEVICE_DT_INST_DEFINE(0, gpio_cc13xx_cc26xx_pm_action);

DEVICE_DT_INST_DEFINE(0, gpio_cc13xx_cc26xx_init, PM_DEVICE_DT_INST_GET(0),
		      &gpio_cc13xx_cc26xx_data_0, &gpio_cc13xx_cc26xx_config_0, PRE_KERNEL_1,
		      CONFIG_GPIO_INIT_PRIORITY, &gpio_cc13xx_cc26xx_driver_api);
