/*
 * Copyright (c) 2026 Conclusive Engineering Sp. z o.o.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdint.h>
#include <zephyr/arch/common/sys_io.h>
#include <zephyr/drivers/pm/cc35xx_pm.h>
#include <zephyr/sys/util.h>

#include <ti/drivers/Power.h>
#include <ti/drivers/power/PowerWFF3.h>

#include <inc/hw_dcan.h>
#include <inc/hw_memmap.h>
#include <inc/hw_types.h>

BUILD_ASSERT(CC35XX_PM_RESOURCE_DCAN == PowerWFF3_PERIPH_DCAN);
BUILD_ASSERT(CC35XX_PM_RESOURCE_SYSTIM == PowerWFF3_PERIPH_SYSTIMER);
BUILD_ASSERT(CC35XX_PM_RESOURCE_UARTLIN2 == PowerWFF3_PERIPH_UARTLIN2);
BUILD_ASSERT(CC35XX_PM_RESOURCE_COUNT <= PowerWFF3_NUMRESOURCES);

#define DCAN_CLOCK_CONFIG (DCAN_CLKCFG_CLKEN | DCAN_CLKCFG_RAMEN | DCAN_CLKCFG_CLKSEL_HOST_DIV2_CLK)

int cc35xx_pm_resource_get(enum cc35xx_pm_resource resource_id)
{
	if ((unsigned int)resource_id >= CC35XX_PM_RESOURCE_COUNT) {
		return -EINVAL;
	}

	Power_setDependency(resource_id);

	/* The Power driver only sets CLKEN; DCAN also needs its message RAM and clock source */
	if (resource_id == CC35XX_PM_RESOURCE_DCAN) {
		sys_write32(DCAN_CLOCK_CONFIG, DCAN_BASE + DCAN_O_CLKCFG);
	}

	return 0;
}

int cc35xx_pm_resource_put(enum cc35xx_pm_resource resource_id)
{
	if ((unsigned int)resource_id >= CC35XX_PM_RESOURCE_COUNT) {
		return -EINVAL;
	}

	if (Power_getDependencyCount(resource_id) == 0) {
		return -EALREADY;
	}

	Power_releaseDependency(resource_id);

	return 0;
}

int cc35xx_pm_resource_refcount(enum cc35xx_pm_resource resource_id)
{
	if ((unsigned int)resource_id >= CC35XX_PM_RESOURCE_COUNT) {
		return -EINVAL;
	}

	return Power_getDependencyCount(resource_id);
}

void cc35xx_pm_resources_resume(void)
{
	if (Power_getDependencyCount(PowerWFF3_PERIPH_DCAN) > 0) {
		sys_write32(DCAN_CLOCK_CONFIG, DCAN_BASE + DCAN_O_CLKCFG);
	}
}
