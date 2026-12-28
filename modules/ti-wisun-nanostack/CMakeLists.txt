# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

# Saved state of the stack in Zephyr settings
if(CONFIG_WISUN_NV_SETTINGS)
  zephyr_library_named(wisun_nv)
  zephyr_library_sources(platform/nv_settings.c)
  zephyr_library_include_directories(platform/include)
endif()

# The Wi-SUN host itself
include(${CMAKE_CURRENT_LIST_DIR}/host.cmake OPTIONAL)
