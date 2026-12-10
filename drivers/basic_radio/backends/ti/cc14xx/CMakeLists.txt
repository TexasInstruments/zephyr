# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

zephyr_library()

# The TRX host library and the certified PHY exports are built from hal_ti
# (ti/trx/ and ti/radio_phys/cc14/). host/hal/ is its Zephyr platform layer.
zephyr_library_sources(
  basic_radio_cc14xx.c
  ti_cc14xx.c
  host/hal/platform_util.c
  host/hal/platform_spi.c
)

# Certified PHYs
zephyr_library_sources_ifdef(
  CONFIG_BASIC_RADIO_CC14XX_PHY_CATALOG
  basic_radio_cc14xx_phy_catalog.c
)

zephyr_library_include_directories(.)
