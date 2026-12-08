/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Certified PHYs of the TI CC14xx TRX, from the SmartRF Studio 8 Wi-SUN
 * Japan multi-PHY export in hal_ti (ti/radio_phys/cc14/).
 */

#include <zephyr/drivers/basic_radio/ti_cc14xx.h>

#include <ti/radio_phys/cc14/rcl_settings_wisun_japan.h>

/* The export's run-time defaults: 920.6 MHz, 14 dBm */
BASIC_RADIO_CC14XX_PHY_DEFINE(basic_radio_cc14xx_phy_wisun_fsk_2b,
			      LRF_frontendRegConfig_wisun_japan, LRF_mainRegConfig_wisun_japan,
			      TRX_txPowerLevelsHigh_wisun_japan, TRX_TxPa_High,
			      TRX_RF_MODE_WISUN_JAPAN, TRX_PHY_FEATURE_FSK_MODE_2B_WISUN_JAPAN,
			      BASIC_RADIO_CC14XX_FRAME_SUN_FSK, 779000000U, 930000000U,
			      920600000U, 14);

const struct basic_radio_cc14xx_phy *const basic_radio_cc14xx_phy_default =
	&basic_radio_cc14xx_phy_wisun_fsk_2b;

/*
 * Standard PHY profiles. A PHY is listed only once it is verified to
 * implement the profile defined in <zephyr/drivers/basic_radio.h>
 * bit-exactly. The Wi-SUN PHY above uses the SUN FSK frame (2-byte PHR,
 * CRC-32), not the profile frame. BASIC_RADIO_STD_PHY_2GFSK_50K needs a
 * PropFSK export with the profile's CRC-16 (polynomial 0x1021) and BT = 0.5
 * shaping: the hal 50 kbps export uses the CC1101 CRC-16 (polynomial 0x8005)
 * and the LRF_shapeBaseGfsk067 shape. The
 * TRX is sub-GHz: BASIC_RADIO_STD_PHY_2GFSK_1M stays NULL.
 */
const struct basic_radio_cc14xx_phy *const
	basic_radio_cc14xx_std_phys[BASIC_RADIO_STD_PHY_COUNT] = {
	[BASIC_RADIO_STD_PHY_2GFSK_1M] = NULL,
	[BASIC_RADIO_STD_PHY_2GFSK_50K] = NULL,
};
