/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Settings backed NVINTF store of the Wi-SUN stack
 * (modules/ti-wisun-nanostack/platform/nv_settings.c), exercised the way the
 * stack uses it: items identified by {system, item, sub}, read back with the
 * exact stored length, deleted by id.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/ztest.h>

#include "nvintf.h"
#include "nv_settings.h"

static NVINTF_nvFuncts_t *nv;

static NVINTF_itemID_t item(uint16_t item_id, uint16_t sub_id)
{
	NVINTF_itemID_t id = {
		.systemID = NVINTF_SYSID_WISUN,
		.itemID = item_id,
		.subID = sub_id,
	};

	return id;
}

static void fill(uint8_t *buf, size_t len, uint8_t seed)
{
	for (size_t i = 0; i < len; i++) {
		buf[i] = (uint8_t)(seed + i);
	}
}

static void *nv_setup(void)
{
	nv = wisun_nv_settings_init();
	zassert_not_null(nv, "store not available");

	return NULL;
}

static void nv_before(void *fixture)
{
	ARG_UNUSED(fixture);

	/* Items used by the tests; absent items are fine */
	for (uint16_t i = 1; i <= 11; i++) {
		(void)nv->deleteItem(item(i, 0));
	}
	(void)nv->deleteItem(item(5, 3));
	(void)nv->deleteItem(item(5, 12));
}

ZTEST(wisun_nv, test_table_has_what_the_stack_calls)
{
	zassert_not_null(nv->writeItem);
	zassert_not_null(nv->readItem);
	zassert_not_null(nv->deleteItem);
	zassert_not_null(nv->getItemLen);
}

ZTEST(wisun_nv, test_missing_item)
{
	uint8_t buf[8];

	zassert_equal(nv->readItem(item(1, 0), 0, sizeof(buf), buf), NVINTF_NOTFOUND);
	zassert_equal(nv->getItemLen(item(1, 0)), 0);
	zassert_equal(nv->deleteItem(item(1, 0)), NVINTF_NOTFOUND);
}

ZTEST(wisun_nv, test_write_read_roundtrip)
{
	uint8_t out[150];
	uint8_t in[150];

	fill(out, sizeof(out), 0x10);
	zassert_equal(nv->writeItem(item(1, 0), sizeof(out), out), NVINTF_SUCCESS);
	zassert_equal(nv->getItemLen(item(1, 0)), sizeof(out));

	memset(in, 0, sizeof(in));
	zassert_equal(nv->readItem(item(1, 0), 0, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, out, sizeof(out));
}

ZTEST(wisun_nv, test_overwrite_changes_content_and_length)
{
	uint8_t first[40];
	uint8_t second[24];
	uint8_t in[40];

	fill(first, sizeof(first), 0x01);
	fill(second, sizeof(second), 0x80);
	zassert_equal(nv->writeItem(item(3, 0), sizeof(first), first), NVINTF_SUCCESS);
	zassert_equal(nv->writeItem(item(3, 0), sizeof(second), second), NVINTF_SUCCESS);

	zassert_equal(nv->getItemLen(item(3, 0)), sizeof(second));
	zassert_equal(nv->readItem(item(3, 0), 0, sizeof(second), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, second, sizeof(second));
}

ZTEST(wisun_nv, test_read_longer_than_item_is_rejected)
{
	uint8_t out[16];
	uint8_t in[32];

	fill(out, sizeof(out), 0x20);
	memset(in, 0xAA, sizeof(in));
	zassert_equal(nv->writeItem(item(2, 0), sizeof(out), out), NVINTF_SUCCESS);

	/* The stack must not take a short item for a full one */
	zassert_equal(nv->readItem(item(2, 0), 0, sizeof(in), in), NVINTF_BADLENGTH);
	for (size_t i = 0; i < sizeof(in); i++) {
		zassert_equal(in[i], 0xAA, "buffer modified on a failed read");
	}
}

ZTEST(wisun_nv, test_read_with_offset)
{
	uint8_t out[32];
	uint8_t in[8];

	fill(out, sizeof(out), 0x40);
	zassert_equal(nv->writeItem(item(4, 0), sizeof(out), out), NVINTF_SUCCESS);

	zassert_equal(nv->readItem(item(4, 0), 20, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, &out[20], sizeof(in));

	zassert_equal(nv->readItem(item(4, 0), 28, sizeof(in), in), NVINTF_BADLENGTH);
	zassert_equal(nv->readItem(item(4, 0), 40, 1, in), NVINTF_BADOFFSET);
}

ZTEST(wisun_nv, test_sub_ids_are_separate_items)
{
	uint8_t a[12];
	uint8_t b[12];
	uint8_t in[12];

	fill(a, sizeof(a), 0x01);
	fill(b, sizeof(b), 0x91);
	zassert_equal(nv->writeItem(item(5, 3), sizeof(a), a), NVINTF_SUCCESS);
	zassert_equal(nv->writeItem(item(5, 12), sizeof(b), b), NVINTF_SUCCESS);

	zassert_equal(nv->readItem(item(5, 3), 0, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, a, sizeof(a));
	zassert_equal(nv->readItem(item(5, 12), 0, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, b, sizeof(b));

	/* An item id that is a prefix of the others is still a different item */
	zassert_equal(nv->readItem(item(5, 0), 0, sizeof(in), in), NVINTF_NOTFOUND);
	zassert_equal(nv->readItem(item(5, 1), 0, sizeof(in), in), NVINTF_NOTFOUND);
}

ZTEST(wisun_nv, test_delete)
{
	uint8_t out[20];
	uint8_t in[20];

	fill(out, sizeof(out), 0x55);
	zassert_equal(nv->writeItem(item(11, 0), sizeof(out), out), NVINTF_SUCCESS);
	zassert_equal(nv->deleteItem(item(11, 0)), NVINTF_SUCCESS);

	zassert_equal(nv->readItem(item(11, 0), 0, sizeof(in), in), NVINTF_NOTFOUND);
	zassert_equal(nv->getItemLen(item(11, 0)), 0);
	zassert_equal(nv->deleteItem(item(11, 0)), NVINTF_NOTFOUND);
}

ZTEST(wisun_nv, test_bad_parameters)
{
	static uint8_t big[CONFIG_WISUN_NV_SETTINGS_ITEM_MAX_SIZE + 1];
	uint8_t buf[4] = {0};

	zassert_equal(nv->writeItem(item(6, 0), sizeof(buf), NULL), NVINTF_BADPARAM);
	zassert_equal(nv->writeItem(item(6, 0), 0, buf), NVINTF_BADPARAM);
	zassert_equal(nv->writeItem(item(6, 0), sizeof(big), big), NVINTF_BADLENGTH);
	zassert_equal(nv->readItem(item(6, 0), 0, sizeof(buf), NULL), NVINTF_BADPARAM);
	zassert_equal(nv->getItemLen(item(6, 0)), 0, "a rejected write left an item behind");
}

ZTEST(wisun_nv, test_create_and_update)
{
	uint8_t out[10];
	uint8_t in[10];

	fill(out, sizeof(out), 0x30);
	zassert_equal(nv->updateItem(item(7, 0), sizeof(out), out), NVINTF_NOTFOUND);
	zassert_equal(nv->createItem(item(7, 0), sizeof(out), out), NVINTF_SUCCESS);
	zassert_equal(nv->createItem(item(7, 0), sizeof(out), out), NVINTF_EXIST);

	fill(out, sizeof(out), 0x60);
	zassert_equal(nv->updateItem(item(7, 0), sizeof(out), out), NVINTF_SUCCESS);
	zassert_equal(nv->readItem(item(7, 0), 0, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, out, sizeof(out));
}

/* What a reset looks like to the store: the backend is read again from flash */
ZTEST(wisun_nv, test_item_survives_backend_reload)
{
	uint8_t out[64];
	uint8_t in[64];

	fill(out, sizeof(out), 0x77);
	zassert_equal(nv->writeItem(item(8, 0), sizeof(out), out), NVINTF_SUCCESS);

	zassert_ok(settings_load());
	nv = wisun_nv_settings_init();
	zassert_not_null(nv);

	memset(in, 0, sizeof(in));
	zassert_equal(nv->readItem(item(8, 0), 0, sizeof(in), in), NVINTF_SUCCESS);
	zassert_mem_equal(in, out, sizeof(out));
}

/*
 * Counts the boots since the storage was last erased, in an item the other
 * tests leave alone. On hardware, reset the board and check that the printed
 * count goes up: that is the stack's "state survives a reset" requirement.
 */
ZTEST(wisun_nv, test_boot_count_across_resets)
{
	NVINTF_itemID_t id = item(0x7f00, 0);
	uint32_t boots = 0;
	uint32_t check = 0;
	uint8_t status = nv->readItem(id, 0, sizeof(boots), &boots);

	zassert_true(status == NVINTF_SUCCESS || status == NVINTF_NOTFOUND, "status %u", status);
	boots++;
	zassert_equal(nv->writeItem(id, sizeof(boots), &boots), NVINTF_SUCCESS);
	zassert_equal(nv->readItem(id, 0, sizeof(check), &check), NVINTF_SUCCESS);
	zassert_equal(check, boots);

	TC_PRINT("boots since the storage was erased: %u\n", boots);
}

ZTEST_SUITE(wisun_nv, NULL, nv_setup, nv_before, NULL, NULL);
