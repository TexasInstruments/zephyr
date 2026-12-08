/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TI CC14xx basic_radio backend: PHY objects and vendor commands.
 *
 * Include this header only in code that defines or names CC14xx PHYs, or
 * uses the CC14xx vendor commands. Code that only selects a PHY through a
 * const struct basic_radio_phy pointer needs <zephyr/drivers/basic_radio.h>
 * only.
 *
 * The CC14xx is an external transceiver (TRX) on SPI. A PHY is a SmartRF
 * Studio 8 RCL code export for the TRX (rcl_settings_<phy>.c/.h), the option
 * mask that selects one of its operating modes, the frame format of that
 * mode, the PA and the default runtime parameters (frequency, TX power)
 * applied when the PHY is selected. The frame format is one of enum
 * basic_radio_cc14xx_frame: SUN FSK, generic FSK (proprietary FSK exports)
 * or SUN O-QPSK. XLR and dual-protocol receive are not supported.
 *
 * The driver stores the register configurations of a PHY on the TRX before
 * the first operation that uses it, and persists them to the TRX NV. A
 * configuration is identified by the CRC-32 of its content: one the TRX
 * already holds, from an earlier boot, is not written again. PHYs of one
 * export share their configurations, so switching between their operating
 * modes only changes the option mask. Switching between exports writes the
 * TRX NV each time.
 *
 * The sync word (SFD) is set by the export and the operating mode:
 * BASIC_RADIO_CFG_SYNC_WORD and the SYNC_WORD flags of the TX and RX
 * parameters return -ENOTSUP.
 *
 * Custom PHY:
 *   1. Export the PHY for the TRX from SmartRF Studio 8 (RCL code export)
 *      and add it to the application:
 *      target_sources(app PRIVATE src/rcl_settings_<phy>.c).
 *   2. Define one PHY object per operating mode:
 * @code
 *   #include <zephyr/drivers/basic_radio/ti_cc14xx.h>
 *   #include "rcl_settings_my.h"
 *
 *   static BASIC_RADIO_CC14XX_PHY_DEFINE(my_phy, LRF_frontendRegConfig_my,
 *                                        LRF_mainRegConfig_my,
 *                                        TRX_txPowerLevelsHigh_my, TRX_TxPa_High,
 *                                        TRX_RF_MODE_MY,
 *                                        TRX_PHY_FEATURE_FSK_MODE_1A_MY,
 *                                        BASIC_RADIO_CC14XX_FRAME_SUN_FSK,
 *                                        863000000U, 870000000U, 868000000U, 14);
 *
 *   const struct basic_radio_config cfg = {
 *           .phy = BASIC_RADIO_CC14XX_PHY(my_phy),
 *   };
 * @endcode
 *      basic_radio_config::phy is an opaque const struct basic_radio_phy
 *      pointer: BASIC_RADIO_CC14XX_PHY() converts a CC14xx PHY object to it.
 *
 * Several custom PHYs: generate them in one export, so they share its
 * register configurations, and define one object per operating mode. To
 * select PHYs by index, keep an array of their pointers, as described for
 * struct basic_radio_phy.
 *
 * An application that selects its own PHY at startup disables
 * CONFIG_BASIC_RADIO_CC14XX_DEFAULT_PHY, so the default PHY is not applied.
 */

#ifndef ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_TI_CC14XX_H_
#define ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_TI_CC14XX_H_

#include <stdint.h>

#include <zephyr/drivers/basic_radio.h>

#include <TRX.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Frame format of a CC14xx PHY operating mode.
 *
 * Selects the payload header the driver exchanges with the TRX, the modem
 * and the largest payload. The over-the-air framing (preamble, sync word,
 * whitening, CRC) is set by the export.
 */
enum basic_radio_cc14xx_frame {
	/** IEEE 802.15.4 SUN FSK: 2-byte PHR, whitened, CRC-32 FCS. Up to 2043 bytes. */
	BASIC_RADIO_CC14XX_FRAME_SUN_FSK = 0,
	/** Generic FSK of a proprietary FSK export: 8-bit length field. Up to 255 bytes. */
	BASIC_RADIO_CC14XX_FRAME_GEN_FSK = 1,
	/** IEEE 802.15.4 SUN O-QPSK, rate mode 0 (6.25 kbps). Up to 2043 bytes. */
	BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM0 = 2,
	/** IEEE 802.15.4 SUN O-QPSK, rate mode 1 (12.5 kbps). Up to 2043 bytes. */
	BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM1 = 3,
	/** IEEE 802.15.4 SUN O-QPSK, rate mode 2 (25 kbps). Up to 2043 bytes. */
	BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM2 = 4,
	/** IEEE 802.15.4 SUN O-QPSK, rate mode 3 (50 kbps). Up to 2043 bytes. */
	BASIC_RADIO_CC14XX_FRAME_SUN_OQPSK_RM3 = 5,
	/** Number of frame formats, not a format. */
	BASIC_RADIO_CC14XX_FRAME_COUNT,
};

/** @brief CC14xx PHY object, passed as BASIC_RADIO_CC14XX_PHY() in basic_radio_config::phy. */
struct basic_radio_cc14xx_phy {
	/** Frontend register configuration (PA tables), LRF_frontendRegConfig_<phy>. */
	const uint32_t *fe_config;
	/** Size of fe_config in bytes, LRF_frontendRegConfig_<phy>_byteCount. */
	const uint32_t *fe_config_len;
	/** Main register configuration, LRF_mainRegConfig_<phy>. */
	const uint32_t *config;
	/** Size of config in bytes, LRF_mainRegConfig_<phy>_byteCount. */
	const uint32_t *config_len;
	/** TX power table of the PA, TRX_txPowerLevels[High]_<phy>. */
	const TRX_TxPowerLevels *power_levels;
	/** Lowest characterized carrier frequency in Hz. */
	uint32_t frequency_min;
	/** Highest characterized carrier frequency in Hz. */
	uint32_t frequency_max;
	/** Carrier frequency in Hz applied when the PHY is selected. */
	uint32_t frequency;
	/** Option mask selecting the operating mode within the export (TRX_PHY_FEATURE_*). */
	uint16_t option_mask;
	/** RF firmware mode of the TRX, a TRX_RfMode. */
	uint8_t rf_mode;
	/** Frame format of the operating mode, an enum basic_radio_cc14xx_frame. */
	uint8_t frame;
	/** PA used for TX and tones, a TRX_TxPa. */
	uint8_t pa;
	/** TX power in dBm applied when the PHY is selected. */
	int8_t tx_power;
};

/**
 * @brief Define a CC14xx PHY object.
 *
 * Expands to a const object definition; prefix it with @c static for a PHY
 * used in one file only.
 *
 * @param _name          Name of the object.
 * @param _fe_config     LRF_frontendRegConfig_<phy>. Its _byteCount is used for the size.
 * @param _config        LRF_mainRegConfig_<phy>. Its _byteCount is used for the size.
 * @param _power_levels  TX power table of the PA, TRX_txPowerLevels[High]_<phy>.
 * @param _pa            PA, TRX_TxPa_Low or TRX_TxPa_High, matching _power_levels.
 * @param _rf_mode       RF firmware mode, TRX_RF_MODE_<PHY> of the export.
 * @param _option_mask   Option mask of the operating mode, TRX_PHY_FEATURE_*.
 * @param _frame         Frame format of the operating mode, BASIC_RADIO_CC14XX_FRAME_*.
 * @param _frequency_min Lowest characterized carrier frequency in Hz.
 * @param _frequency_max Highest characterized carrier frequency in Hz.
 * @param _frequency     Default carrier frequency in Hz, a multiple of 1 kHz.
 * @param _tx_power      Default TX power in dBm, within _power_levels.
 */
#define BASIC_RADIO_CC14XX_PHY_DEFINE(_name, _fe_config, _config, _power_levels, _pa, _rf_mode,    \
				      _option_mask, _frame, _frequency_min, _frequency_max,        \
				      _frequency, _tx_power)                                       \
	const struct basic_radio_cc14xx_phy _name = {                                              \
		.fe_config = (_fe_config),                                                         \
		.fe_config_len = &_fe_config##_byteCount,                                          \
		.config = (_config),                                                               \
		.config_len = &_config##_byteCount,                                                \
		.power_levels = &(_power_levels),                                                  \
		.frequency_min = (_frequency_min),                                                 \
		.frequency_max = (_frequency_max),                                                 \
		.frequency = (_frequency),                                                         \
		.option_mask = (_option_mask),                                                     \
		.rf_mode = (_rf_mode),                                                             \
		.frame = (_frame),                                                                 \
		.pa = (_pa),                                                                       \
		.tx_power = (_tx_power),                                                           \
	}

/**
 * @brief Opaque PHY pointer of a CC14xx PHY object, for basic_radio_config::phy.
 *
 * @param _name Name of the object given to BASIC_RADIO_CC14XX_PHY_DEFINE().
 */
#define BASIC_RADIO_CC14XX_PHY(_name) ((const struct basic_radio_phy *)&(_name))

/**
 * @name Certified PHYs
 *
 * Defined in drivers/basic_radio/backends/ti/cc14xx/
 * basic_radio_cc14xx_phy_catalog.c, built with
 * CONFIG_BASIC_RADIO_CC14XX_PHY_CATALOG.
 * @{
 */

/**
 * @brief Wi-SUN SUN FSK operating mode 2b: 100 kbps, modulation index 1.0.
 *
 * 779 to 930 MHz, high PA. Default 920.6 MHz, 14 dBm.
 */
extern const struct basic_radio_cc14xx_phy basic_radio_cc14xx_phy_wisun_fsk_2b;

/**
 * @brief PHY applied at init, one of the certified PHYs.
 *
 * Applied only with CONFIG_BASIC_RADIO_CC14XX_DEFAULT_PHY.
 */
extern const struct basic_radio_cc14xx_phy *const basic_radio_cc14xx_phy_default;

/**
 * @brief Catalog PHYs of the standard PHY profiles, indexed by enum basic_radio_std_phy.
 *
 * NULL for a profile the catalog has no PHY for. Returned by
 * basic_radio_phy_get_std().
 */
extern const struct basic_radio_cc14xx_phy *const
	basic_radio_cc14xx_std_phys[BASIC_RADIO_STD_PHY_COUNT];

/** @} */

/**
 * @name Vendor commands for basic_radio_ext_ctl()
 *
 * High byte 0x02 is the TI CC14xx vendor tag, so a command sent to another
 * backend returns -ENOTSUP.
 * @{
 */

/** @brief Vendor command IDs. */
enum ti_cc14xx_ext_cmd {
	TI_CC14XX_EXT_GET_STATS = 0x02000001, /**< arg: struct ti_cc14xx_ext_stats */
};

/**
 * @brief Argument of TI_CC14XX_EXT_GET_STATS.
 *
 * Counters since init. basic_radio_ext_ctl() returns -EINVAL unless
 * arg_sz is sizeof(struct ti_cc14xx_ext_stats).
 */
struct ti_cc14xx_ext_stats {
	uint32_t rx_ok;      /**< Packets reported with BASIC_RADIO_EVT_RX_PKT. */
	uint32_t rx_dropped; /**< Packets longer than the maximum payload length, dropped. */
	uint32_t tx_ok;      /**< Packets sent. */
	uint32_t tx_err;     /**< Transmissions that ended with an error. */
};

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_TI_CC14XX_H_ */
