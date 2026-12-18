/*
 * Copyright (c) 2025 Intel Corporation
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <zephyr/kernel.h>

int main(void)
{
	int k_idle_min_residency_time =
		DT_PROP(DT_PATH(zephyr_user), k_idle_state_min_residency_time);
	/* The policy only enters a state if the sleep covers its residency and exit latency */
	int stop0_min_residency_time = DT_PROP(DT_NODELABEL(stop0), min_residency_us) +
				       DT_PROP_OR(DT_NODELABEL(stop0), exit_latency_us, 0);
	int stop1_min_residency_time = DT_PROP(DT_NODELABEL(stop1), min_residency_us) +
				       DT_PROP_OR(DT_NODELABEL(stop1), exit_latency_us, 0);
	int stop2_min_residency_time = DT_PROP(DT_NODELABEL(stop2), min_residency_us) +
				       DT_PROP_OR(DT_NODELABEL(stop2), exit_latency_us, 0);

	while (1) {
		printk("\nGoing to k_cpu_idle.\n");
		k_usleep(k_idle_min_residency_time);
		printk("\nWake Up.\n");
		printk("\nGoing to state 0.\n");
		k_usleep(stop0_min_residency_time);
		printk("\nWake Up.\n");
		printk("\nGoing to state 1.\n");
		k_usleep(stop1_min_residency_time);
		printk("\nWake Up.\n");
		printk("\nGoing to state 2.\n");
		k_usleep(stop2_min_residency_time);
		printk("\nWake Up.\n");

		/* Anti-sleeping loop */
		while (1) {
			arch_nop();
		}
	}
	return 0;
}
