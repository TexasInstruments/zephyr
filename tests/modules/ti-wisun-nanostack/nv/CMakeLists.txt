# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(wisun_nv_settings)

# NVINTF types and the store's entry point (the store itself is built by
# modules/ti-wisun-nanostack when CONFIG_WISUN_NV_SETTINGS=y)
target_include_directories(app PRIVATE
  ${ZEPHYR_BASE}/modules/ti-wisun-nanostack/platform/include)

target_sources(app PRIVATE src/main.c)
