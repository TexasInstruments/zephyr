# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

zephyr_sources(soc.c)
zephyr_sources(ccfg.c)
zephyr_include_directories(.)

zephyr_library_sources_ifdef(CONFIG_PM power.c)
zephyr_library_sources_ifdef(CONFIG_POWEROFF poweroff.c)

# CC13x4 has no ROM TRNG functions, so the driverlib TRNG implementation is needed by the entropy
# driver. hal_ti does not build trng.c for this device, so build it here.
zephyr_library_sources_ifdef(CONFIG_ENTROPY_CC13XX_CC26XX_RNG
  ${ZEPHYR_HAL_TI_MODULE_DIR}/simplelink/source/ti/devices/cc13x4_cc26x4/driverlib/trng.c)

zephyr_linker_sources_ifdef(CONFIG_HAS_TI_CCFG SECTIONS ccfg.ld)

set(SOC_LINKER_SCRIPT ${ZEPHYR_BASE}/include/zephyr/arch/arm/cortex_m/scripts/linker.ld CACHE INTERNAL "")
