/*
 * Copyright (c) 2026 Conclusive Engineering Sp. z o.o.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/drivers/pm/cc35xx_pm.h>
#include <zephyr/pm/policy.h>

#include <string.h>
#include <zephyr/init.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/pm.h>
#include <zephyr/sys/sys_io.h>
#include <cmsis_core.h>

#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerWFF3.h>

#include <inc/hw_types.h>
#include <inc/hw_memmap.h>
#include <inc/hw_hostmcu_aon.h>
#include <inc/hw_rtc.h>
#include <inc/hw_systim.h>
#include <inc/hw_ints.h>

#define SYSTIMER_CHANNEL_COUNT 5U

extern int_fast16_t PowerWFF3_notify(uint_fast16_t eventType);

const PowerWFF3_Config PowerWFF3_config = {
	.policyInitFxn = NULL,
	.policyFxn = NULL,
};

/* Keep PM states locked until the wake sources are configured. */
static int cc35xx_pm_early_lock(void)
{
	pm_policy_state_all_lock_get();
	return 0;
}

SYS_INIT(cc35xx_pm_early_lock, PRE_KERNEL_1, 0);

static void configure_wake_sources(void)
{
	/* Wake on the GPIO OR event (any enabled pin edge), not on the AND event. */
	sys_set_bits(HOSTMCU_AON_BASE + HOSTMCU_AON_O_CFGWICSNS,
		     HOSTMCU_AON_CFGWICSNS_VAL_WUSRC1_EN);
	sys_clear_bits(HOSTMCU_AON_BASE + HOSTMCU_AON_O_CFGWICSNS,
		       HOSTMCU_AON_CFGWICSNS_VAL_WUSRC0_EN);
	sys_set_bits(HOSTMCU_AON_BASE + HOSTMCU_AON_O_CFGWUTP, HOSTMCU_AON_CFGWUTP_VAL_WUSRC1);
	/* Leave watchdog ownership with its driver when it is enabled. */
	if (!IS_ENABLED(CONFIG_WATCHDOG)) {
		sys_clear_bits(HOSTMCU_AON_BASE + HOSTMCU_AON_O_CFGWDT, HOSTMCU_AON_CFGWDT_EN);
	}
	irq_disable(INT_DEBUGSS_HOST_CSYSPWRUPREQ_IRQn);
	NVIC_ClearPendingIRQ(INT_DEBUGSS_HOST_CSYSPWRUPREQ_IRQn);
}

static int cc35xx_pm_init(void)
{
	Power_init();
	Power_disablePolicy();
	configure_wake_sources();
	pm_policy_state_all_lock_put();
	return 0;
}

SYS_INIT(cc35xx_pm_init, APPLICATION, 99);

static void cc35xx_pm_sleep(void)
{
	uint32_t systim_timeouts[SYSTIMER_CHANNEL_COUNT];
	uint32_t systim_armset;
	uint32_t systim_imask;

	systim_imask = sys_read32(SYSTIM_BASE + SYSTIM_O_IBM);
	systim_armset = sys_read32(SYSTIM_BASE + SYSTIM_O_ARMSET);
	for (uint32_t i = 0U; i < SYSTIMER_CHANNEL_COUNT; i++) {
		systim_timeouts[i] =
			sys_read32(SYSTIM_BASE + SYSTIM_O_CH0CCSR + (i * sizeof(uint32_t)));
	}

	if (Power_sleep(PowerWFF3_SLEEP) != Power_SOK) {
		return;
	}

	while ((sys_read32(SYSTIM_BASE + SYSTIM_O_STA) &
		(SYSTIM_STA_VAL_M | SYSTIM_STA_SYNCUP_M)) != SYSTIM_STA_VAL_RUN) {
	}
	memcpy((void *)(SYSTIM_BASE + SYSTIM_O_CH0CCSR), systim_timeouts, sizeof(systim_timeouts));
	sys_write32(systim_armset, SYSTIM_BASE + SYSTIM_O_ARMSET);
	sys_write32(systim_imask, SYSTIM_BASE + SYSTIM_O_IBM);

	cc35xx_pm_resources_resume();
	PowerWFF3_notify(PowerWFF3_AWAKE_SLEEP);
}

__weak void pm_state_set(enum pm_state state, uint8_t substate_id)
{
	bool sleep_allowed;

	ARG_UNUSED(substate_id);
	/* Zephyr 4.4 releases the idle IRQ lock in post_ops after device resume. */
	__disable_irq();
	irq_unlock(0);
	__DSB();
	__ISB();

	sleep_allowed = (state == PM_STATE_STANDBY) &&
			((Power_getConstraintMask() & BIT(PowerWFF3_DISALLOW_SLEEP)) == 0U) &&
			((sys_read32(RTC_BASE + RTC_O_MIS) & RTC_MIS_EV0) == 0U) &&
			((sys_read32(HOSTMCU_AON_BASE + HOSTMCU_AON_O_WUREQ) &
			  sys_read32(HOSTMCU_AON_BASE + HOSTMCU_AON_O_CFGWICSNS)) == 0U);

	if (sleep_allowed) {
		cc35xx_pm_sleep();
	} else {
		__DSB();
		PowerWFF3_doWFI();
	}
}

__weak void pm_state_exit_post_ops(enum pm_state state, uint8_t substate_id)
{
	ARG_UNUSED(state);
	ARG_UNUSED(substate_id);
	irq_unlock(0);
	__enable_irq();
	__ISB();
}
