/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef WISUN_RCP_HOST_NV_SETTINGS_H_
#define WISUN_RCP_HOST_NV_SETTINGS_H_

#include "nvintf.h"

/**
 * Initialize the settings backed NV store (CONFIG_WISUN_NV_SETTINGS).
 *
 * @return The NVINTF function table, or NULL if settings cannot be used.
 */
NVINTF_nvFuncts_t *wisun_nv_settings_init(void);

#endif /* WISUN_RCP_HOST_NV_SETTINGS_H_ */
