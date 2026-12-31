/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_cc13xx_cc26xx_timer_counter

#include <zephyr/device.h>
#include <zephyr/drivers/counter.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <driverlib/prcm.h>
#include <driverlib/timer.h>
#include <inc/hw_gpt.h>
#include <inc/hw_memmap.h>
#include <inc/hw_types.h>
#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerCC26XX.h>

LOG_MODULE_REGISTER(counter_cc13xx_cc26xx_timer, CONFIG_COUNTER_LOG_LEVEL);

/*
 * The GPT is used as a single 32-bit, up-counting, periodic timer (Timer A). It is clocked by the
 * system clock (TRM section 17).
 * TODO: Clock frequency can be settable via KConfig, see TOP:PRCM:GPTCLKDIV
 */
#define GPT_CLOCK_FREQ ((uint32_t)DT_PROP(DT_PATH(cpus, cpu_0), clock_frequency))

/*
 * The GPT has a single match register, so the alarm channels are multiplexed in software: the
 * match register is armed with the channel that expires first and re-armed after every expiry.
 */
#define COUNTER_CC13XX_CC26XX_NUM_CHANNELS 2

struct counter_cc13xx_cc26xx_config {
	struct counter_config_info info;
	uint32_t base;
	void (*irq_config)(const struct device *dev);
	uint32_t irqn;
};

struct counter_cc13xx_cc26xx_alarm {
	counter_alarm_callback_t cb;
	void *user_data;
	uint32_t target;
	/* Counter value when the alarm was set, used to tell if the target has been passed */
	uint32_t start;
	/* Target already passed, expire the alarm from the ISR */
	bool force;
};

struct counter_cc13xx_cc26xx_data {
	struct counter_cc13xx_cc26xx_alarm alarm[COUNTER_CC13XX_CC26XX_NUM_CHANNELS];
	counter_top_callback_t top_cb;
	void *top_user_data;
	uint32_t top;
	uint32_t guard;
	/* Value currently programmed in the match register, valid when armed */
	uint32_t armed_target;
	uint8_t armed_mask;
	bool armed;
	bool running;
};

static int get_timer_inst_number(uint32_t base)
{
	switch (base) {
	case GPT0_BASE:
		return 0;
	case GPT1_BASE:
		return 1;
	case GPT2_BASE:
		return 2;
	case GPT3_BASE:
		return 3;
	default:
		CODE_UNREACHABLE;
	}
}

static int counter_cc13xx_cc26xx_start(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;

	if (data->running) {
		return 0;
	}

#ifdef CONFIG_PM
	Power_setConstraint(PowerCC26XX_DISALLOW_STANDBY);
#endif
	TimerEnable(config->base, TIMER_A);
	data->running = true;

	return 0;
}

static int counter_cc13xx_cc26xx_stop(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;

	if (!data->running) {
		return 0;
	}

	TimerDisable(config->base, TIMER_A);
#ifdef CONFIG_PM
	Power_releaseConstraint(PowerCC26XX_DISALLOW_STANDBY);
#endif
	data->running = false;

	return 0;
}

static int counter_cc13xx_cc26xx_get_value(const struct device *dev, uint32_t *ticks)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;

	*ticks = HWREG(config->base + GPT_O_TAV);

	return 0;
}

/* Distance in ticks from @p from up to @p to, modulo the counter period (top + 1) */
static uint32_t counter_cc13xx_cc26xx_ticks_dist(const struct counter_cc13xx_cc26xx_data *data,
						 uint32_t to, uint32_t from)
{
	uint64_t period = (uint64_t)data->top + 1U;

	return (uint32_t)(((uint64_t)to + period - from) % period);
}

static bool counter_cc13xx_cc26xx_any_alarm_active(const struct counter_cc13xx_cc26xx_data *data)
{
	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		if (data->alarm[i].cb != NULL) {
			return true;
		}
	}

	return false;
}

static bool counter_cc13xx_cc26xx_any_alarm_forced(const struct counter_cc13xx_cc26xx_data *data)
{
	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		if (data->alarm[i].cb != NULL && data->alarm[i].force) {
			return true;
		}
	}

	return false;
}

/*
 * Program the match register with the channel that expires first. Must be called with the GPT
 * interrupt locked out, or from the ISR.
 */
static void counter_cc13xx_cc26xx_alarm_rearm(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	uint32_t best_remaining = 0U;
	uint8_t mask = 0U;
	bool passed = false;
	uint32_t now;
	int best = -1;

	/* A pending match is handled, and the match register re-armed, by the ISR */
	if ((HWREG(config->base + GPT_O_MIS) & GPT_MIS_TAMMIS) != 0U) {
		return;
	}

	now = HWREG(config->base + GPT_O_TAV);

	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		struct counter_cc13xx_cc26xx_alarm *alarm = &data->alarm[i];
		uint32_t total;
		uint32_t elapsed;

		/* Forced alarms are expired by the ISR */
		if ((alarm->cb == NULL) || alarm->force) {
			continue;
		}

		/*
		 * The match is only generated on equality, so a target that the counter has already
		 * passed would not fire until the counter wraps. Judge it from the value at the
		 * time the alarm was set, not from now, and expire it from the ISR instead.
		 */
		total = counter_cc13xx_cc26xx_ticks_dist(data, alarm->target, alarm->start);
		elapsed = counter_cc13xx_cc26xx_ticks_dist(data, now, alarm->start);
		if (elapsed >= total) {
			alarm->force = true;
			passed = true;
			continue;
		}

		if ((best < 0) || ((total - elapsed) < best_remaining)) {
			best = i;
			best_remaining = total - elapsed;
		}
	}

	if (passed) {
		NVIC_SetPendingIRQ(config->irqn);
	}

	if (best < 0) {
		HWREG(config->base + GPT_O_IMR) &= ~GPT_IMR_TAMIM;
		data->armed = false;
		data->armed_mask = 0U;
		return;
	}

	data->armed = true;
	data->armed_target = data->alarm[best].target;

	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		if ((data->alarm[i].cb != NULL) && !data->alarm[i].force &&
		    (data->alarm[i].target == data->armed_target)) {
			mask |= BIT(i);
		}
	}
	data->armed_mask = mask;

	HWREG(config->base + GPT_O_TAMATCHR) = data->armed_target;
	HWREG(config->base + GPT_O_ICLR) = GPT_ICLR_TAMCINT;
	HWREG(config->base + GPT_O_IMR) |= GPT_IMR_TAMIM;

	/* The counter may have passed the target while the match register was programmed */
	if (counter_cc13xx_cc26xx_ticks_dist(data, HWREG(config->base + GPT_O_TAV),
					     data->alarm[best].start) >=
	    counter_cc13xx_cc26xx_ticks_dist(data, data->alarm[best].target,
					     data->alarm[best].start)) {
		data->alarm[best].force = true;
		NVIC_SetPendingIRQ(config->irqn);
	}
}

static int counter_cc13xx_cc26xx_set_alarm(const struct device *dev, uint8_t chan_id,
					   const struct counter_alarm_cfg *alarm_cfg)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	bool absolute = (alarm_cfg->flags & COUNTER_ALARM_CFG_ABSOLUTE) != 0U;
	bool expire_when_late = (alarm_cfg->flags & COUNTER_ALARM_CFG_EXPIRE_WHEN_LATE) != 0U;
	struct counter_cc13xx_cc26xx_alarm *alarm;
	uint32_t now;
	uint32_t target;
	bool late = false;
	unsigned int key;

	if (chan_id >= COUNTER_CC13XX_CC26XX_NUM_CHANNELS) {
		return -ENOTSUP;
	}

	if (alarm_cfg->ticks > data->top) {
		return -EINVAL;
	}

	alarm = &data->alarm[chan_id];

	key = irq_lock();

	if (alarm->cb != NULL) {
		irq_unlock(key);
		return -EBUSY;
	}

	now = HWREG(config->base + GPT_O_TAV);

	if (absolute) {
		target = alarm_cfg->ticks;
		/* Target is late if it lies within the guard period behind the counter */
		late = counter_cc13xx_cc26xx_ticks_dist(data, now, target) <= data->guard;
	} else {
		target =
			(uint32_t)(((uint64_t)now + alarm_cfg->ticks) % ((uint64_t)data->top + 1U));
	}

	if (late && !expire_when_late) {
		irq_unlock(key);
		return -ETIME;
	}

	data->armed_mask &= ~BIT(chan_id);
	alarm->cb = alarm_cfg->callback;
	alarm->user_data = alarm_cfg->user_data;
	alarm->target = target;
	alarm->start = now;

	if (late) {
		alarm->force = true;
		NVIC_SetPendingIRQ(config->irqn);
		irq_unlock(key);
		return -ETIME;
	}

	counter_cc13xx_cc26xx_alarm_rearm(dev);
	irq_unlock(key);

	return 0;
}

static int counter_cc13xx_cc26xx_cancel_alarm(const struct device *dev, uint8_t chan_id)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	bool match_wanted = false;
	unsigned int key;

	if (chan_id >= COUNTER_CC13XX_CC26XX_NUM_CHANNELS) {
		return -ENOTSUP;
	}

	key = irq_lock();

	data->armed_mask &= ~BIT(chan_id);
	data->alarm[chan_id].cb = NULL;
	data->alarm[chan_id].user_data = NULL;
	data->alarm[chan_id].force = false;

	if (!counter_cc13xx_cc26xx_any_alarm_forced(data)) {
		NVIC_ClearPendingIRQ(config->irqn);
	}

	/* A pending match must stay only if another channel was armed for that same match */
	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		if ((data->alarm[i].cb != NULL) && !data->alarm[i].force && data->armed &&
		    ((data->armed_mask & BIT(i)) != 0U) &&
		    (data->alarm[i].target == data->armed_target)) {
			match_wanted = true;
		}
	}

	if (!match_wanted) {
		HWREG(config->base + GPT_O_ICLR) = GPT_ICLR_TAMCINT;
	}

	counter_cc13xx_cc26xx_alarm_rearm(dev);
	irq_unlock(key);

	return 0;
}

static int counter_cc13xx_cc26xx_set_top_value(const struct device *dev,
					       const struct counter_top_cfg *cfg)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	bool dont_reset = (cfg->flags & COUNTER_TOP_CFG_DONT_RESET) != 0U;
	bool reset_when_late = (cfg->flags & COUNTER_TOP_CFG_RESET_WHEN_LATE) != 0U;
	int ret = 0;

	if (counter_cc13xx_cc26xx_any_alarm_active(data)) {
		return -EBUSY;
	}

	if (cfg->ticks == 0U) {
		return -EINVAL;
	}

	if (dont_reset && !reset_when_late) {
		if (HWREG(config->base + GPT_O_TAV) >= cfg->ticks) {
			return -ETIME;
		}
	}

	HWREG(config->base + GPT_O_IMR) &= ~GPT_IMR_TATOIM;
	HWREG(config->base + GPT_O_ICLR) = GPT_ICLR_TATOCINT;

	data->top = cfg->ticks;
	data->top_cb = cfg->callback;
	data->top_user_data = cfg->user_data;
	HWREG(config->base + GPT_O_TAILR) = cfg->ticks;

	if (!dont_reset) {
		HWREG(config->base + GPT_O_TAV) = 0U;
	} else if (HWREG(config->base + GPT_O_TAV) >= cfg->ticks) {
		HWREG(config->base + GPT_O_TAV) = 0U;
		ret = -ETIME;
	}

	if (cfg->callback != NULL) {
		HWREG(config->base + GPT_O_IMR) |= GPT_IMR_TATOIM;
	}

	return ret;
}

static uint32_t counter_cc13xx_cc26xx_get_pending_int(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;

	return HWREG(config->base + GPT_O_MIS) & (GPT_IMR_TAMIM | GPT_IMR_TATOIM);
}

static uint32_t counter_cc13xx_cc26xx_get_top_value(const struct device *dev)
{
	struct counter_cc13xx_cc26xx_data *data = dev->data;

	return data->top;
}

static uint32_t counter_cc13xx_cc26xx_get_guard_period(const struct device *dev, uint32_t flags)
{
	struct counter_cc13xx_cc26xx_data *data = dev->data;

	ARG_UNUSED(flags);

	return data->guard;
}

static int counter_cc13xx_cc26xx_set_guard_period(const struct device *dev, uint32_t guard,
						  uint32_t flags)
{
	struct counter_cc13xx_cc26xx_data *data = dev->data;

	ARG_UNUSED(flags);

	if (guard > data->top) {
		return -EINVAL;
	}

	data->guard = guard;

	return 0;
}

static uint32_t counter_cc13xx_cc26xx_get_freq(const struct device *dev)
{
	ARG_UNUSED(dev);

	return GPT_CLOCK_FREQ;
}

static void counter_cc13xx_cc26xx_isr(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	struct counter_cc13xx_cc26xx_alarm expired[COUNTER_CC13XX_CC26XX_NUM_CHANNELS] = {0};
	uint32_t status = HWREG(config->base + GPT_O_MIS);
	bool match = (status & GPT_MIS_TAMMIS) != 0U;

	HWREG(config->base + GPT_O_ICLR) = status;

	/* Collect the channels that expired; a forced channel does not need a match */
	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		struct counter_cc13xx_cc26xx_alarm *alarm = &data->alarm[i];
		bool matched = match && data->armed && ((data->armed_mask & BIT(i)) != 0U) &&
			       (alarm->target == data->armed_target);

		if (alarm->cb == NULL) {
			continue;
		}

		if (alarm->force || matched) {
			expired[i] = *alarm;
			alarm->cb = NULL;
			alarm->user_data = NULL;
			alarm->force = false;
			data->armed_mask &= ~BIT(i);
		}
	}

	/* One-shot: re-arm for the remaining channels before calling so a callback can set new ones
	 */
	counter_cc13xx_cc26xx_alarm_rearm(dev);

	for (int i = 0; i < COUNTER_CC13XX_CC26XX_NUM_CHANNELS; i++) {
		if (expired[i].cb != NULL) {
			expired[i].cb(dev, i, expired[i].target, expired[i].user_data);
		}
	}

	if (((status & GPT_MIS_TATOMIS) != 0U) && (data->top_cb != NULL)) {
		data->top_cb(dev, data->top_user_data);
	}
}

static int counter_cc13xx_cc26xx_init(const struct device *dev)
{
	const struct counter_cc13xx_cc26xx_config *config = dev->config;
	struct counter_cc13xx_cc26xx_data *data = dev->data;
	uint32_t inst = get_timer_inst_number(config->base);

#ifdef CONFIG_PM
	/* Set dependency on the GPT resource to turn on power domains */
	Power_setDependency(inst);
#else
	uint32_t periph = PRCM_PERIPH_TIMER0 + inst;

	/* Enable peripheral power domain. */
	PRCMPowerDomainOn(PRCM_DOMAIN_PERIPH);

	/* Enable the GPT peripheral clock in run, sleep and deep sleep modes. */
	PRCMPeripheralRunEnable(periph);
	PRCMPeripheralSleepEnable(periph);
	PRCMPeripheralDeepSleepEnable(periph);

	/* Load PRCM settings. */
	PRCMLoadSet();
	while (!PRCMLoadGet()) {
		continue;
	}
#endif /* CONFIG_PM */

	/* Peripheral should not be accessed until power domain is on. */
	while (PRCMPowerDomainsAllOn(PRCM_DOMAIN_PERIPH) != PRCM_DOMAIN_POWER_ON) {
		continue;
	}

	TimerDisable(config->base, TIMER_BOTH);

	/* 32-bit timer, Timer A periodic and counting up. */
	HWREG(config->base + GPT_O_CFG) = GPT_CFG_CFG_32BIT_TIMER;
	HWREG(config->base + GPT_O_TAMR) =
		GPT_TAMR_TAMR_PERIODIC | GPT_TAMR_TACDIR_UP | GPT_TAMR_TAMIE_EN;
	/* Stall timer when debugging. */
	HWREG(config->base + GPT_O_CTL) |= GPT_CTL_TASTALL;

	data->top = config->info.max_top_value;
	HWREG(config->base + GPT_O_TAILR) = data->top;
	HWREG(config->base + GPT_O_IMR) = 0U;
	HWREG(config->base + GPT_O_ICLR) = 0xFFFFFFFFU;

	config->irq_config(dev);

	return 0;
}

static DEVICE_API(counter, counter_cc13xx_cc26xx_api) = {
	.start = counter_cc13xx_cc26xx_start,
	.stop = counter_cc13xx_cc26xx_stop,
	.get_value = counter_cc13xx_cc26xx_get_value,
	.set_alarm = counter_cc13xx_cc26xx_set_alarm,
	.cancel_alarm = counter_cc13xx_cc26xx_cancel_alarm,
	.set_top_value = counter_cc13xx_cc26xx_set_top_value,
	.get_pending_int = counter_cc13xx_cc26xx_get_pending_int,
	.get_top_value = counter_cc13xx_cc26xx_get_top_value,
	.get_freq = counter_cc13xx_cc26xx_get_freq,
	.get_guard_period = counter_cc13xx_cc26xx_get_guard_period,
	.set_guard_period = counter_cc13xx_cc26xx_set_guard_period,
};

/* The counter node is a child of the GPT node, which owns the registers and interrupts */
#define COUNTER_CC13XX_CC26XX_TIMER(inst) DT_INST_PARENT(inst)

#define COUNTER_CC13XX_CC26XX_INIT(inst)                                                           \
	static void counter_cc13xx_cc26xx_irq_config_##inst(const struct device *dev)              \
	{                                                                                          \
		/* Timer A interrupt (first entry in the parent's interrupts) */                   \
		IRQ_CONNECT(DT_IRQ_BY_IDX(COUNTER_CC13XX_CC26XX_TIMER(inst), 0, irq),              \
			    DT_IRQ_BY_IDX(COUNTER_CC13XX_CC26XX_TIMER(inst), 0, priority),         \
			    counter_cc13xx_cc26xx_isr, DEVICE_DT_INST_GET(inst), 0);               \
		irq_enable(DT_IRQ_BY_IDX(COUNTER_CC13XX_CC26XX_TIMER(inst), 0, irq));              \
	}                                                                                          \
                                                                                                   \
	static const struct counter_cc13xx_cc26xx_config counter_cc13xx_cc26xx_config_##inst = {   \
		.info =                                                                            \
			{                                                                          \
				.max_top_value = UINT32_MAX,                                       \
				.freq = GPT_CLOCK_FREQ,                                            \
				.flags = COUNTER_CONFIG_INFO_COUNT_UP,                             \
				.channels = COUNTER_CC13XX_CC26XX_NUM_CHANNELS,                    \
			},                                                                         \
		.base = DT_REG_ADDR(COUNTER_CC13XX_CC26XX_TIMER(inst)),                            \
		.irq_config = counter_cc13xx_cc26xx_irq_config_##inst,                             \
		.irqn = DT_IRQ_BY_IDX(COUNTER_CC13XX_CC26XX_TIMER(inst), 0, irq),                  \
	};                                                                                         \
                                                                                                   \
	static struct counter_cc13xx_cc26xx_data counter_cc13xx_cc26xx_data_##inst;                \
                                                                                                   \
	DEVICE_DT_INST_DEFINE(inst, counter_cc13xx_cc26xx_init, NULL,                              \
			      &counter_cc13xx_cc26xx_data_##inst,                                  \
			      &counter_cc13xx_cc26xx_config_##inst, POST_KERNEL,                   \
			      CONFIG_COUNTER_INIT_PRIORITY, &counter_cc13xx_cc26xx_api);

DT_INST_FOREACH_STATUS_OKAY(COUNTER_CC13XX_CC26XX_INIT)
