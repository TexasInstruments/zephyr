/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/init.h>
#include <zephyr/sys/reboot.h>
#include <driverlib/setup.h>
#include <driverlib/sys_ctrl.h>

static int ti_cc13x4_cc26x4_init(void)
{
	/* Perform necessary trim of the device. */
	SetupTrimDevice();
	/*values for the analog peripherals from FCFG*/

	return 0;
}

/* Call initialisation function as early as possible */
SYS_INIT(ti_cc13x4_cc26x4_init, EARLY, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT);

#ifdef CONFIG_REBOOT
/*
 * Override the weak sys_arch_reboot() of the ARM Cortex-M port. NVIC_SystemReset() is replaced
 * by the system reset of the power controller, which resets the whole device, including the RF
 * core and the AON domain.
 */
FUNC_NORETURN void sys_arch_reboot(int type)
{
	ARG_UNUSED(type);

	SysCtrlSystemReset();

	CODE_UNREACHABLE;
}
#endif /* CONFIG_REBOOT */
