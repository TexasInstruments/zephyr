/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx.h>
#include <zephyr/ztest.h>

#include "trx_emul.h"

#define ANSWER_TIMEOUT K_MSEC(500)
#define NUM_PINGS      12

static const struct device *const trx0 = DEVICE_DT_GET(DT_NODELABEL(trx0));
static const struct device *const trx1 = DEVICE_DT_GET(DT_NODELABEL(trx1));
static const struct emul *const emul0 = EMUL_DT_GET(DT_NODELABEL(trx0));
static const struct emul *const emul1 = EMUL_DT_GET(DT_NODELABEL(trx1));

struct answers {
	struct k_sem sem;
	atomic_t count;
	atomic_t errors;
	atomic_t busy;
	uint64_t events;
	const struct device *dev;
	bool call_from_cb;
	/* Start a second time sync from the capture callback, and what it returned */
	bool sync_from_capture;
	int sync_ret;
};

static struct answers ans0;
static struct answers ans1;

static void general_cb(const struct device *dev, const void *ctx, const struct ti_cc14xx_req *req,
		       uint64_t events, void *user_data)
{
	struct answers *a = user_data;

	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(req);

	a->events |= events;
	atomic_inc(&a->errors);
}

static struct answers *answers_of(const struct device *dev)
{
	return (dev == trx0) ? &ans0 : &ans1;
}

static void answer_cb(const struct device *dev, const void *ctx, const struct ti_cc14xx_req *req,
		      uint64_t events, void *user_data)
{
	struct answers *a = answers_of(dev);

	ARG_UNUSED(ctx);
	ARG_UNUSED(req);
	ARG_UNUSED(user_data);

	a->events |= events;
	if ((events & TI_CC14XX_EVT_LAST_STATUS_ERROR) != 0U) {
		atomic_inc(&a->errors);
	}
	if (a->sync_from_capture && ((events & TI_CC14XX_EVT_CAPTURE_HOST_TIME) != 0U)) {
		a->sync_ret = ti_cc14xx_start_time_sync(dev, answer_cb);
	}
	if (a->call_from_cb) {
		/* A callback must not wait for an API call: it gets -EBUSY or runs */
		int ret = ti_cc14xx_get_rssi(dev, NULL);

		if (ret == -EBUSY) {
			atomic_inc(&a->busy);
		}
	}
	atomic_inc(&a->count);
	k_sem_give(&a->sem);
}

static void wait_answers(struct answers *a, int n)
{
	while (atomic_get(&a->count) < n) {
		zassert_ok(k_sem_take(&a->sem, ANSWER_TIMEOUT), "%d of %d answers",
			   (int)atomic_get(&a->count), n);
	}
}

static void check_stats(const struct emul *e)
{
	struct trx_emul_stats st;

	trx_emul_get_stats(e, &st);
	zassert_equal(st.bad_crc, 0, "host CRC errors");
	zassert_equal(st.bad_tid, 0, "host TID out of sequence");
	zassert_equal(st.bad_blocks, 0, "malformed host blocks");
	zassert_equal(st.dropped, 0, "emulator answer queue overflow");
}

static void reset(struct answers *a, const struct device *dev)
{
	k_sem_init(&a->sem, 0, K_SEM_MAX_LIMIT);
	atomic_clear(&a->count);
	atomic_clear(&a->errors);
	atomic_clear(&a->busy);
	a->events = 0U;
	a->dev = dev;
	a->call_from_cb = false;
	a->sync_from_capture = false;
	a->sync_ret = 0;
}

static void before(void *f)
{
	ARG_UNUSED(f);

	trx_emul_reset(emul0);
	trx_emul_reset(emul1);
	reset(&ans0, trx0);
	reset(&ans1, trx1);
}

static void after(void *f)
{
	ARG_UNUSED(f);

	(void)ti_cc14xx_close(trx0);
	(void)ti_cc14xx_close(trx1);
}

ZTEST(ti_cc14xx, test_ready)
{
	zassert_true(device_is_ready(trx0));
	zassert_true(device_is_ready(trx1));
}

ZTEST(ti_cc14xx, test_not_open)
{
	zassert_equal(ti_cc14xx_ping(trx0, 0U, answer_cb), -ENODEV);
	zassert_equal(ti_cc14xx_close(trx0), -EALREADY);
	zassert_equal(ti_cc14xx_open(trx0, NULL, NULL), -EINVAL);
}

ZTEST(ti_cc14xx, test_open_close)
{
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_equal(ti_cc14xx_open(trx0, general_cb, &ans0), -EALREADY);
	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_CONFIG_LIST], 1);
	zassert_ok(ti_cc14xx_close(trx0));
	zassert_equal(ti_cc14xx_close(trx0), -EALREADY);

	/* Open again after close starts a new session */
	trx_emul_reset(emul0);
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	check_stats(emul0);
	zassert_equal(atomic_get(&ans0.errors), 0);
}

ZTEST(ti_cc14xx, test_open_rejected)
{
	trx_emul_set_status(emul0, TI_CC14XX_REQ_CONFIG_LIST, TI_CC14XX_STATUS_FAILURE);
	zassert_equal(ti_cc14xx_open(trx0, general_cb, &ans0), -EIO);
	/* A failed open leaves the device closed and ready for the next open */
	zassert_equal(ti_cc14xx_ping(trx0, 0U, answer_cb), -ENODEV);
	trx_emul_set_status(emul0, TI_CC14XX_REQ_CONFIG_LIST, TI_CC14XX_STATUS_SUCCESS);
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
}

ZTEST(ti_cc14xx, test_answers_in_order)
{
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	for (int i = 0; i < NUM_PINGS; i++) {
		zassert_ok(ti_cc14xx_ping(trx0, (uint8_t)i, answer_cb));
	}
	wait_answers(&ans0, NUM_PINGS);
	zassert_true((ans0.events & TI_CC14XX_EVT_PING_COMPLETE) != 0U);
	zassert_equal(atomic_get(&ans0.errors), 0);

	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_PING], NUM_PINGS);
	/* Small requests are packed: fewer blocks than requests */
	zassert_true(st.blocks < (NUM_PINGS + 1), "%u blocks", st.blocks);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_two_phase_read)
{
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	/* Each answer comes with filler records, past the first read */
	trx_emul_set_padding(emul0, 6U);
	for (int i = 0; i < 4; i++) {
		zassert_ok(ti_cc14xx_ping(trx0, (uint8_t)i, answer_cb));
	}
	wait_answers(&ans0, 4);

	trx_emul_get_stats(emul0, &st);
	zassert_true(st.second_reads > 0U, "no second read");
	zassert_equal(atomic_get(&ans0.errors), 0);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_error_status)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	trx_emul_set_status(emul0, TI_CC14XX_REQ_UTIL_RSSI, TI_CC14XX_STATUS_INVALID_STATE);
	zassert_ok(ti_cc14xx_get_rssi(trx0, answer_cb));
	wait_answers(&ans0, 1);
	zassert_true((ans0.events & TI_CC14XX_EVT_LAST_STATUS_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_GET_RSSI_COMPLETE) != 0U);
}

ZTEST(ti_cc14xx, test_lost_block)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	trx_emul_corrupt_next(emul0);
	zassert_ok(ti_cc14xx_ping(trx0, 0U, answer_cb));
	/* The request fails instead of waiting for an answer that is lost */
	wait_answers(&ans0, 1);
	zassert_true((ans0.events & TI_CC14XX_EVT_LAST_STATUS_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_TRANSPORT_ERROR) != 0U);
	/* Nothing more is taken for the lost link */
	zassert_equal(ti_cc14xx_ping(trx0, 1U, answer_cb), -ENETDOWN);

	/* Close and open resynchronize the link */
	zassert_ok(ti_cc14xx_close(trx0));
	trx_emul_reset(emul0);
	reset(&ans0, trx0);
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_ok(ti_cc14xx_ping(trx0, 1U, answer_cb));
	wait_answers(&ans0, 1);
	zassert_equal(atomic_get(&ans0.errors), 0);
}

ZTEST(ti_cc14xx, test_lost_answer)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	trx_emul_drop_next_answer(emul0);
	zassert_ok(ti_cc14xx_ping(trx0, 0U, answer_cb));
	/* The second ping leaves in its own block, after the first is not answered */
	k_msleep(20);
	zassert_ok(ti_cc14xx_ping(trx0, 1U, answer_cb));
	/* Its answer must not complete the first ping: both fail and the link is lost */
	wait_answers(&ans0, 2);
	zassert_true((ans0.events & TI_CC14XX_EVT_LAST_STATUS_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_TRANSPORT_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_PING_COMPLETE) == 0U);
}

ZTEST(ti_cc14xx, test_config_rejected)
{
	/* Three fragments, so the first rejection comes without a store complete */
	static const uint32_t cfg[64] = {[0] = 0x11111111U};
	const uint64_t evts = TI_CC14XX_EVT_CONFIG_STORE_COMPLETE;
	const int fragments = DIV_ROUND_UP(sizeof(cfg), 112U);

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	trx_emul_set_status(emul0, TI_CC14XX_REQ_CONFIG_STORE, TI_CC14XX_STATUS_FAILURE);
	zassert_ok(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, sizeof(cfg), 0xBBU, false,
					  answer_cb, evts));
	/* Every rejected fragment is reported, also to a caller that only asked for the end */
	wait_answers(&ans0, fragments);
	zassert_equal(atomic_get(&ans0.errors), fragments);

	/* The TRX did not take it, so the same reference is sent again */
	trx_emul_set_status(emul0, TI_CC14XX_REQ_CONFIG_STORE, TI_CC14XX_STATUS_SUCCESS);
	zassert_ok(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, sizeof(cfg), 0xBBU, false,
					  answer_cb, evts));
	wait_answers(&ans0, fragments + 1);
	zassert_equal(atomic_get(&ans0.errors), fragments);
	zassert_equal(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, sizeof(cfg), 0xBBU,
					     false, answer_cb, evts),
		      -EALREADY);
}

ZTEST(ti_cc14xx, test_time_sync)
{
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	/* A sync started between the capture and the TRX time must not get in */
	ans0.sync_from_capture = true;
	for (int round = 1; round <= 2; round++) {
		ans0.sync_ret = 0;
		zassert_ok(ti_cc14xx_start_time_sync(trx0, answer_cb));
		/* The capture at the chip select deassert, then the TRX time */
		wait_answers(&ans0, 2 * round);
		zassert_equal(ans0.sync_ret, -EBUSY, "overlapping sync returned %d", ans0.sync_ret);
	}
	zassert_true((ans0.events & TI_CC14XX_EVT_CAPTURE_HOST_TIME) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_RECEIVED_TRX_TIME) != 0U);
	zassert_equal(atomic_get(&ans0.errors), 0);
	/* No callback is left over from the refused calls */
	k_msleep(20);
	zassert_equal(atomic_get(&ans0.count), 4);
	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_UTIL_TIME], 2);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_time_sync_not_answered)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	trx_emul_drop_next_answer(emul0);
	zassert_ok(ti_cc14xx_start_time_sync(trx0, answer_cb));
	/* The capture, then the failure once the answer is overdue: no request follows */
	wait_answers(&ans0, 2);
	zassert_true((ans0.events & TI_CC14XX_EVT_CAPTURE_HOST_TIME) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_LAST_STATUS_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_RECEIVED_TRX_TIME) == 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_TRANSPORT_ERROR) != 0U);
	zassert_equal(ti_cc14xx_start_time_sync(trx0, answer_cb), -ENETDOWN);

	/* The next session can synchronize again */
	zassert_ok(ti_cc14xx_close(trx0));
	trx_emul_reset(emul0);
	reset(&ans0, trx0);
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_ok(ti_cc14xx_start_time_sync(trx0, answer_cb));
	wait_answers(&ans0, 2);
	zassert_true((ans0.events & TI_CC14XX_EVT_RECEIVED_TRX_TIME) != 0U);
	zassert_equal(atomic_get(&ans0.errors), 0);
}

ZTEST(ti_cc14xx, test_lost_link_fails_queued)
{
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	/* Let the TRX get ready after the open, so the first request starts a transfer */
	k_msleep(5);
	trx_emul_corrupt_next(emul0);
	/*
	 * The first ping leaves at once in its own block and the others wait in a
	 * second block. The answer to the first one is corrupted.
	 */
	for (int i = 0; i < NUM_PINGS; i++) {
		zassert_ok(ti_cc14xx_ping(trx0, (uint8_t)i, answer_cb));
	}
	wait_answers(&ans0, NUM_PINGS);
	zassert_true((ans0.events & TI_CC14XX_EVT_TRANSPORT_ERROR) != 0U);
	zassert_true((ans0.events & TI_CC14XX_EVT_PING_COMPLETE) == 0U);
	/* Every ping failed, and the general callback got the transport error once */
	zassert_equal(atomic_get(&ans0.errors), NUM_PINGS + 1);

	/* The block that waited never reached the TRX, and nothing follows it */
	zassert_equal(ti_cc14xx_ping(trx0, 0U, answer_cb), -ENETDOWN);
	k_msleep(20);
	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_PING], 1, "%u pings reached the TRX",
		      st.requests[TI_CC14XX_REQ_PING]);
	zassert_equal(atomic_get(&ans0.count), NUM_PINGS);
}

ZTEST(ti_cc14xx, test_config_store)
{
	static const uint32_t cfg[64] = {[0] = 0x12345678U, [63] = 0x9ABCDEF0U};
	const uint64_t evts = TI_CC14XX_EVT_CONFIG_STORE_COMPLETE;
	struct trx_emul_stats st;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_equal(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, 3U, 1U, false,
					     answer_cb, evts),
		      -EINVAL, "length not in words");
	zassert_equal(ti_cc14xx_store_config(trx0, TI_CC14XX_MAX_CONFIGS, (const uint8_t *)cfg,
					     sizeof(cfg), 1U, false, answer_cb, evts),
		      -EINVAL);

	zassert_ok(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, sizeof(cfg), 0xAAU, false,
					  answer_cb, evts));
	/* One callback for the store, after its last fragment */
	wait_answers(&ans0, 1);
	zassert_true((ans0.events & TI_CC14XX_EVT_CONFIG_STORE_COMPLETE) != 0U);
	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_CONFIG_STORE], DIV_ROUND_UP(sizeof(cfg), 112U),
		      "%u fragments", st.requests[TI_CC14XX_REQ_CONFIG_STORE]);

	/* The same reference is already stored */
	zassert_equal(ti_cc14xx_store_config(trx0, 1U, (const uint8_t *)cfg, sizeof(cfg), 0xAAU,
					     false, answer_cb, evts),
		      -EALREADY);
	zassert_ok(ti_cc14xx_persist_config(trx0, 1U));
	zassert_equal(ti_cc14xx_persist_config(trx0, 2U), -EINVAL, "unknown config");
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_stream_store)
{
	static uint8_t pkt[300];
	struct trx_emul_stats st;

	for (size_t i = 0U; i < sizeof(pkt); i++) {
		pkt[i] = (uint8_t)i;
	}
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_ok(ti_cc14xx_store_stream(trx0, 0U, pkt, sizeof(pkt),
					  TI_CC14XX_RETENTION_FLUSH_NEVER, answer_cb,
					  TI_CC14XX_EVT_STREAM_STORE_COMPLETE));
	wait_answers(&ans0, 1);
	zassert_true((ans0.events & TI_CC14XX_EVT_STREAM_STORE_COMPLETE) != 0U);
	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.requests[TI_CC14XX_REQ_STREAM_STORE], 3, "%u fragments",
		      st.requests[TI_CC14XX_REQ_STREAM_STORE]);
	zassert_equal(ti_cc14xx_store_stream(trx0, TI_CC14XX_MAX_STREAMS, pkt, sizeof(pkt),
					     TI_CC14XX_RETENTION_FLUSH_NEVER, answer_cb, 0U),
		      -EINVAL);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_stream_streaming)
{
	/* Longer than the two fragments sent before the TRX asks for more */
	static uint8_t pkt[1000];
	struct trx_emul_stats st;

	for (size_t i = 0U; i < sizeof(pkt); i++) {
		pkt[i] = (uint8_t)i;
	}
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	for (int round = 0; round < 3; round++) {
		zassert_ok(ti_cc14xx_store_stream(trx0, 2U, pkt, sizeof(pkt),
						  TI_CC14XX_RETENTION_FLUSH_STREAMING, answer_cb,
						  TI_CC14XX_EVT_STREAM_STORE_COMPLETE));
		wait_answers(&ans0, round + 1);
	}

	trx_emul_get_stats(emul0, &st);
	zassert_equal(st.streams_done, 3);
	zassert_equal(st.stream_errors, 0, "stream bytes out of order");
	zassert_equal(st.requests[TI_CC14XX_REQ_STREAM_STORE], 3 * DIV_ROUND_UP(sizeof(pkt), 118U),
		      "%u fragments", st.requests[TI_CC14XX_REQ_STREAM_STORE]);
	zassert_equal(atomic_get(&ans0.errors), 0);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_cmd_store)
{
	static struct ti_cc14xx_req_cmd_store cmds[2] = {
		{.slot = 0U, .cmd_id = TI_CC14XX_RADIO_CMD_TRANSMIT},
		{.slot = 1U, .cmd_id = TI_CC14XX_RADIO_CMD_TRANSMIT},
	};
	static struct ti_cc14xx_req_cmd_store bad = {.slot = TI_CC14XX_MAX_COMMANDS};

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_equal(ti_cc14xx_submit_cmd(trx0, 0U), -EINVAL, "nothing stored");
	zassert_equal(ti_cc14xx_store_cmds(trx0, &bad, 1U, NULL, answer_cb, 0U), -EINVAL);
	/* A submit of a slot that holds no command, alone and behind a store */
	zassert_equal(ti_cc14xx_store_cmds(trx0, NULL, 0U, &cmds[1], answer_cb, 0U), -EINVAL);
	zassert_equal(ti_cc14xx_store_cmds(trx0, cmds, 1U, &cmds[1], answer_cb, 0U), -EINVAL);
	zassert_equal(ti_cc14xx_submit_cmd(trx0, 0U), -EINVAL, "the store was not sent");
	zassert_equal(atomic_get(&ans0.count), 0);

	zassert_ok(ti_cc14xx_store_cmds(trx0, cmds, ARRAY_SIZE(cmds), &cmds[1], answer_cb,
					TI_CC14XX_EVT_CMD_STORE_COMPLETE |
						TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE));
	/* Two stores and the submit */
	wait_answers(&ans0, 3);
	zassert_ok(ti_cc14xx_submit_cmd(trx0, 0U));
	zassert_ok(ti_cc14xx_stop_cmd(trx0, 1U, TI_CC14XX_STOP_GRACEFUL));
	wait_answers(&ans0, 5);
	zassert_equal(atomic_get(&ans0.errors), 0);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_call_from_callback)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	ans0.call_from_cb = true;
	zassert_ok(ti_cc14xx_ping(trx0, 0U, answer_cb));
	/* The callback calls the API: it must not deadlock the SPI worker */
	wait_answers(&ans0, 1);
	zassert_equal(ti_cc14xx_close(trx0), 0);
	ans0.call_from_cb = false;
}

static void close_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_msleep(1);
	zassert_ok(ti_cc14xx_close(p1));
}

K_THREAD_STACK_DEFINE(close_stack, 2048);
static struct k_thread close_thread;

ZTEST(ti_cc14xx, test_close_during_calls)
{
	int ok = 0;
	int ret;

	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	k_thread_create(&close_thread, close_stack, K_THREAD_STACK_SIZEOF(close_stack), close_entry,
			(void *)trx0, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);

	/* Calls keep coming while the other thread closes the device */
	do {
		ret = ti_cc14xx_ping(trx0, 0U, answer_cb);
		if (ret == 0) {
			ok++;
		}
		/* Simulated time only advances while the thread sleeps */
		k_sleep(K_TICKS(1));
	} while ((ret == 0) || (ret == -ENOMEM));

	zassert_equal(ret, -ENODEV, "after close: %d", ret);
	k_thread_join(&close_thread, K_FOREVER);
	zassert_true(ok > 0);

	/* The next session starts clean */
	trx_emul_reset(emul0);
	reset(&ans0, trx0);
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_ok(ti_cc14xx_ping(trx0, 1U, answer_cb));
	wait_answers(&ans0, 1);
	check_stats(emul0);
}

static void pinger(void *p1, void *p2, void *p3)
{
	const struct device *dev = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (int i = 0; i < NUM_PINGS; i++) {
		zassert_ok(ti_cc14xx_ping(dev, (uint8_t)i, answer_cb));
	}
}

K_THREAD_STACK_DEFINE(pinger_stack, 2048);
static struct k_thread pinger_thread;

ZTEST(ti_cc14xx, test_two_threads)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	k_thread_create(&pinger_thread, pinger_stack, K_THREAD_STACK_SIZEOF(pinger_stack), pinger,
			(void *)trx0, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	pinger((void *)trx0, NULL, NULL);
	k_thread_join(&pinger_thread, K_FOREVER);
	wait_answers(&ans0, 2 * NUM_PINGS);
	zassert_equal(atomic_get(&ans0.errors), 0);
	check_stats(emul0);
}

ZTEST(ti_cc14xx, test_two_devices_one_bus)
{
	zassert_ok(ti_cc14xx_open(trx0, general_cb, &ans0));
	zassert_ok(ti_cc14xx_open(trx1, general_cb, &ans1));
	trx_emul_set_padding(emul0, 6U);
	trx_emul_set_padding(emul1, 6U);

	k_thread_create(&pinger_thread, pinger_stack, K_THREAD_STACK_SIZEOF(pinger_stack), pinger,
			(void *)trx1, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	pinger((void *)trx0, NULL, NULL);
	k_thread_join(&pinger_thread, K_FOREVER);

	wait_answers(&ans0, NUM_PINGS);
	wait_answers(&ans1, NUM_PINGS);
	zassert_equal(atomic_get(&ans0.errors), 0);
	zassert_equal(atomic_get(&ans1.errors), 0);
	check_stats(emul0);
	check_stats(emul1);
}

ZTEST_SUITE(ti_cc14xx, NULL, NULL, before, after, NULL);
