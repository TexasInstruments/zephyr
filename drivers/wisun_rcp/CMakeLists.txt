# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

zephyr_library_named(wisun_rcp_link)
zephyr_library_include_directories(.)

# Each layer comes with its own change
foreach(src trx_spi_core.c trx_spi_link.c trx_link_zephyr.c mt_msg.c)
  if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/${src})
    zephyr_library_sources(${src})
  endif()
endforeach()
