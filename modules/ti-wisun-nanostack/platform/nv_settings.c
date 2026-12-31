/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 * SPDX-License-Identifier: Apache-2.0
 *
 * TI NV interface (NVINTF) on the Zephyr settings subsystem.
 *
 * The Wi-SUN stack persists its security material (network info, PMK/PTK,
 * frame counters) and its RPL state through an NVINTF function table. Each
 * NV item {system, item, sub} is one settings value named
 * "wisun/nv/<system>/<item>/<sub>" (hex), so the storage backend (NVS, ZMS,
 * file...) and its flash partition are whatever settings is configured with.
 *
 * Only the operations the stack calls are provided (write, read, delete,
 * length, create/update as write aliases). This file depends on settings and
 * nvintf.h only, so it is unit tested without the stack (tests/modules/ti-wisun-nanostack/nv).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "nvintf.h"
#include "nv_settings.h"

LOG_MODULE_REGISTER(wisun_nv, CONFIG_WISUN_NV_SETTINGS_LOG_LEVEL);

#define NV_KEY_PREFIX  "wisun/nv"
/* "wisun/nv/" + "ff/ffff/ffff" + NUL */
#define NV_KEY_MAX_LEN (sizeof(NV_KEY_PREFIX) + 1 + 2 + 1 + 4 + 1 + 4)

/* Serializes the scratch buffer and check-then-write sequences (Zephyr mutexes nest) */
static K_MUTEX_DEFINE(nv_lock);
static uint8_t nv_scratch[CONFIG_WISUN_NV_SETTINGS_ITEM_MAX_SIZE];
static bool nv_ready;

static void nv_key(char *key, NVINTF_itemID_t id)
{
	(void)snprintf(key, NV_KEY_MAX_LEN, NV_KEY_PREFIX "/%x/%x/%x", id.systemID, id.itemID,
		       id.subID);
}

struct nv_load_ctx {
	uint8_t *buf;
	size_t buf_len;
	/* Stored length of the item, or -ENOENT while not found */
	ssize_t item_len;
	/* Result of the read into buf (bytes), when buf is set */
	ssize_t read_len;
};

static int nv_load_cb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg,
		      void *param)
{
	struct nv_load_ctx *ctx = param;

	/* Exact key only: the remaining name is empty for the item itself */
	if (key != NULL && key[0] != '\0') {
		return 0;
	}

	ctx->item_len = (ssize_t)len;
	if (ctx->buf != NULL) {
		ctx->read_len = read_cb(cb_arg, ctx->buf, MIN(len, ctx->buf_len));
	}

	return 0;
}

/* Loads the item; returns its stored length or a negative errno */
static ssize_t nv_load(NVINTF_itemID_t id, uint8_t *buf, size_t buf_len)
{
	struct nv_load_ctx ctx = {
		.buf = buf,
		.buf_len = buf_len,
		.item_len = -ENOENT,
	};
	char key[NV_KEY_MAX_LEN];
	int ret;

	nv_key(key, id);
	ret = settings_load_subtree_direct(key, nv_load_cb, &ctx);
	if (ret < 0) {
		return ret;
	}
	if (ctx.item_len < 0) {
		return -ENOENT;
	}
	if (buf != NULL && ctx.read_len != (ssize_t)MIN((size_t)ctx.item_len, buf_len)) {
		return -EIO;
	}

	return ctx.item_len;
}

static uint8_t nv_write(NVINTF_itemID_t id, uint16_t len, void *buf)
{
	char key[NV_KEY_MAX_LEN];
	int ret;

	if (!nv_ready) {
		return NVINTF_NOTREADY;
	}
	if (buf == NULL || len == 0U) {
		return NVINTF_BADPARAM;
	}
	if (len > sizeof(nv_scratch)) {
		LOG_ERR("item %x/%x/%x: %u bytes exceeds the %zu byte limit", id.systemID,
			id.itemID, id.subID, len, sizeof(nv_scratch));
		return NVINTF_BADLENGTH;
	}

	nv_key(key, id);
	k_mutex_lock(&nv_lock, K_FOREVER);
	ret = settings_save_one(key, buf, len);
	k_mutex_unlock(&nv_lock);
	if (ret < 0) {
		LOG_ERR("write %s failed (%d)", key, ret);
		return NVINTF_FAILURE;
	}
	LOG_DBG("wrote %s (%u bytes)", key, len);

	return NVINTF_SUCCESS;
}

static uint8_t nv_read(NVINTF_itemID_t id, uint16_t offset, uint16_t len, void *buf)
{
	uint8_t status = NVINTF_SUCCESS;
	ssize_t item_len;

	if (!nv_ready) {
		return NVINTF_NOTREADY;
	}
	if (buf == NULL) {
		return NVINTF_BADPARAM;
	}

	k_mutex_lock(&nv_lock, K_FOREVER);

	item_len = nv_load(id, nv_scratch, sizeof(nv_scratch));
	if (item_len == -ENOENT) {
		status = NVINTF_NOTFOUND;
	} else if (item_len < 0 || (size_t)item_len > sizeof(nv_scratch)) {
		status = NVINTF_FAILURE;
	} else if (offset > item_len) {
		status = NVINTF_BADOFFSET;
	} else if ((size_t)offset + len > (size_t)item_len) {
		/* Never hand back a partially filled buffer as a valid item */
		status = NVINTF_BADLENGTH;
	} else {
		memcpy(buf, &nv_scratch[offset], len);
	}

	k_mutex_unlock(&nv_lock);

	return status;
}

static uint32_t nv_item_len(NVINTF_itemID_t id)
{
	ssize_t item_len;

	if (!nv_ready) {
		return 0U;
	}
	item_len = nv_load(id, NULL, 0);

	return item_len < 0 ? 0U : (uint32_t)item_len;
}

static uint8_t nv_delete(NVINTF_itemID_t id)
{
	char key[NV_KEY_MAX_LEN];
	uint8_t status = NVINTF_SUCCESS;

	if (!nv_ready) {
		return NVINTF_NOTREADY;
	}

	k_mutex_lock(&nv_lock, K_FOREVER);

	if (nv_load(id, NULL, 0) == -ENOENT) {
		status = NVINTF_NOTFOUND;
	} else {
		nv_key(key, id);
		if (settings_delete(key) < 0) {
			status = NVINTF_FAILURE;
		}
	}

	k_mutex_unlock(&nv_lock);

	return status;
}

/* Writes the item only if it is there (must_exist) or only if it is not. A failed look-up
 * is an error, not a missing item.
 */
static uint8_t nv_write_if(NVINTF_itemID_t id, uint32_t len, void *buf, bool must_exist)
{
	ssize_t item_len;
	uint8_t status;

	if (!nv_ready) {
		return NVINTF_NOTREADY;
	}
	if (len > UINT16_MAX) {
		return NVINTF_BADLENGTH;
	}

	k_mutex_lock(&nv_lock, K_FOREVER);

	item_len = nv_load(id, NULL, 0);
	if (item_len < 0 && item_len != -ENOENT) {
		status = NVINTF_FAILURE;
	} else if ((item_len > 0) != must_exist) {
		status = must_exist ? NVINTF_NOTFOUND : NVINTF_EXIST;
	} else {
		status = nv_write(id, (uint16_t)len, buf);
	}

	k_mutex_unlock(&nv_lock);

	return status;
}

static uint8_t nv_create(NVINTF_itemID_t id, uint32_t len, void *buf)
{
	return nv_write_if(id, len, buf, false);
}

static uint8_t nv_update(NVINTF_itemID_t id, uint32_t len, void *buf)
{
	return nv_write_if(id, len, buf, true);
}

static NVINTF_nvFuncts_t nv_functions = {
	.createItem = nv_create,
	.updateItem = nv_update,
	.deleteItem = nv_delete,
	.readItem = nv_read,
	.writeItem = nv_write,
	.getItemLen = nv_item_len,
};

NVINTF_nvFuncts_t *wisun_nv_settings_init(void)
{
	int ret = settings_subsys_init();

	if (ret < 0) {
		LOG_ERR("settings init failed (%d): no persistent storage", ret);
		nv_ready = false;
		return NULL;
	}
	nv_ready = true;

	return &nv_functions;
}
