/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * RF driver callback that sets the SKY13317 antenna switch of the LP-EM-CC1354P10 boards to the
 * path of the PHY that the RF core is being set up for.
 *
 * The switch pins are DIO34, DIO3 and DIO35. The GPIO port of the SoC is 32 bits wide in the
 * Zephyr GPIO API, so DIO34 and DIO35 cannot be addressed with it. The pins are therefore driven
 * with the driverlib GPIO functions, which cover DIO0 to DIO47. The pin numbers and their order
 * (2.4 GHz, high PA, Sub-1 GHz) come from the "gpios" property of the antenna switch node.
 *
 * Path       DIO34 DIO3  DIO35
 * ========== ===== ===== =====
 * Off        0     0     0
 * 2.4 GHz    1     0     0
 * Sub-1 GHz  0     0     1
 * High PA    0     1     0
 *
 * With the standard PA the pin of the band is driven high as a plain GPIO. With the high PA,
 * the RF core drives the switch itself, as in the TI SimpleLink SDK: DIO3 gets the PA enable
 * signal (RFC_GPO3) and the pin of the band the LNA enable signal (RFC_GPO0), so that the
 * path follows TX and RX. The 802.15.4 drivers only use the standard PA at the moment.
 */

#define DT_DRV_COMPAT skyworks_sky13317

#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <ti/drivers/rf/RF.h>
#include <driverlib/gpio.h>
#include <driverlib/ioc.h>
#include <driverlib/interrupt.h>

#define ANT_PIN_24G  0
#define ANT_PIN_PA   1
#define ANT_PIN_SUBG 2

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1, "one SKY13317 node is supported");
BUILD_ASSERT(DT_INST_PROP_LEN(0, gpios) == 3, "gpios must list the 2.4 GHz, PA and Sub-1 GHz pins");

#define ANT_GPIO_PIN(idx) DT_INST_GPIO_PIN_BY_IDX(0, gpios, idx)

static const uint8_t ant_pins[] = {
	ANT_GPIO_PIN(ANT_PIN_24G),
	ANT_GPIO_PIN(ANT_PIN_PA),
	ANT_GPIO_PIN(ANT_PIN_SUBG),
};

/*
 * Set the switch for a band (ANT_PIN_24G or ANT_PIN_SUBG), or turn all paths off with -1.
 * Standard PA: the pin of the band is high. High PA: the RF core drives DIO3 and the pin of
 * the band.
 */
static void board_antenna_select(int band, bool high_pa)
{
	for (size_t i = 0; i < ARRAY_SIZE(ant_pins); i++) {
		uint32_t port = IOC_PORT_GPIO;
		bool high = false;

		if (band >= 0) {
			if (high_pa) {
				if (i == ANT_PIN_PA) {
					port = IOC_PORT_RFC_GPO3;
				} else if ((int)i == band) {
					port = IOC_PORT_RFC_GPO0;
				}
			} else if ((int)i == band) {
				high = true;
			}
		}

		/* Switch the path off before the pin changes function */
		GPIO_clearDio(ant_pins[i]);
		IOCPortConfigureSet(ant_pins[i], port, IOC_STD_OUTPUT);
		GPIO_setOutputEnableDio(ant_pins[i], GPIO_OUTPUT_ENABLE);

		if (high) {
			GPIO_setDio(ant_pins[i]);
		}
	}
}

static int board_antenna_init(void)
{
	/* All paths off until the RF core is set up */
	board_antenna_select(-1, false);

	return 0;
}

SYS_INIT(board_antenna_init, POST_KERNEL, CONFIG_BOARD_ANTENNA_INIT_PRIO);

static void board_rf_callback(RF_Handle client, RF_GlobalEvent events, void *arg)
{
	if (events & RF_GlobalEventRadioSetup) {
		const RF_RadioSetup *setup = arg;
		const bool high_pa = RF_getTxPower(client).paType == RF_TxPowerTable_HighPA;
		uint8_t lo_divider;

		/* The LO divider is 0 for 2.4 GHz and non-zero for Sub-1 GHz */
		switch (setup->common.commandNo) {
		case CMD_PROP_RADIO_DIV_SETUP:
			lo_divider = setup->prop_div.loDivider;
			break;
		case CMD_RADIO_SETUP:
			lo_divider = setup->common.loDivider;
			break;
		default:
			lo_divider = 0;
			break;
		}

		board_antenna_select((lo_divider & RF_LODIVIDER_MASK) != 0 ? ANT_PIN_SUBG
									   : ANT_PIN_24G,
				     high_pa);
	} else {
		board_antenna_select(-1, false);
	}
}

const RFCC26XX_HWAttrsV2 RFCC26XX_hwAttrs = {
	.hwiPriority = INT_PRI_LEVEL7,
	.swiPriority = 0,
	.xoscHfAlwaysNeeded = true,
	.globalCallback = board_rf_callback,
	.globalEventMask = (RF_GlobalEventRadioSetup | RF_GlobalEventRadioPowerDown),
};
