# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0

board_runner_args(jlink "--device=CC1354P10")
board_runner_args(openocd --cmd-pre-init "source [find board/ti_lp_em_cc13x4.cfg]")

# OpenOCD first: it is the default runner, as the on-board debug probe is an XDS110
include(${ZEPHYR_BASE}/boards/common/openocd.board.cmake)
include(${ZEPHYR_BASE}/boards/common/jlink.board.cmake)

# The Zephyr SDK OpenOCD has no CC13x4 support (no board/ti_lp_em_cc13x4.cfg or
# target/ti_cc13x4.cfg), so use TI's OpenOCD from TI_OPENOCD_INSTALL_DIR. Search
# its scripts too: the SDK copy of target/ti-cjtag.cfg is older and is otherwise
# found first.
include(${ZEPHYR_BASE}/boards/common/ti_openocd.board.cmake)
if(EXISTS "$ENV{TI_OPENOCD_INSTALL_DIR}/share/openocd/scripts")
  set(OPENOCD_DEFAULT_PATH $ENV{TI_OPENOCD_INSTALL_DIR}/share/openocd/scripts)
else()
  message(STATUS "lp_em_cc1354p10: set TI_OPENOCD_INSTALL_DIR to flash with TI's OpenOCD")
endif()
