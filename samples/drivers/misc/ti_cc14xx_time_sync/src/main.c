/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* The GenFSK PHY uses a 1-byte length header */
#define TX_PACKET_HEADER_LENGTH 1U
#define TX_PAYLOAD_LENGTH       20U
#define TX_PACKET_LENGTH        (TX_PACKET_HEADER_LENGTH + TX_PAYLOAD_LENGTH)
#define TX_INTERVAL_MS          100U
#define TX_INTERVAL_US          (TX_INTERVAL_MS * USEC_PER_MSEC)
#define SYNC_INTERVAL_MS        5000U
/* Packets sent between two time syncs */
#define TX_PER_SYNC             DIV_ROUND_UP(SYNC_INTERVAL_MS, TX_INTERVAL_MS)

#define TX_CMD_SLOT  0U
#define TX_STREAM_ID 0U
#define RF_CONFIG_ID 1U

/*
 * Identifies the content of the settings table: the driver skips a store whose
 * reference is already on the TRX. The GenFSK samples share one table.
 */
#define RF_CONFIG_REFERENCE 0x6F5C0001U

/* Channel and power of the exported PHY, see src/settings/README.md */
#define TX_FREQUENCY_KHZ 868000U
/* An entry of the power table of the low-power PA */
#define TX_POWER_DBM     5

/* Clock defaults of the transceiver firmware for the BP-EM-CC1407P-SE */
#define XOSC_CAP_TRIM   0x23U
#define XOSC_IREF       5U
/* 2 ms, in 16 us units */
#define TCXO_WAIT_DELAY 125U

/* TI_CC14XX_CLOCK_XOSC for a crystal, TI_CC14XX_CLOCK_TCXO for a TCXO */
#ifndef SAMPLE_CLOCK_SOURCE
#define SAMPLE_CLOCK_SOURCE TI_CC14XX_CLOCK_XOSC
#endif

#define STEP_TIMEOUT K_SECONDS(5)

/* A transmit command completes one interval after its submit, within the step timeout */
BUILD_ASSERT(TX_INTERVAL_MS <= 4000U, "raise STEP_TIMEOUT with TX_INTERVAL_MS");

#define TI_CC14XX_NODE DT_NODELABEL(ti_cc14xx)

#if !DT_NODE_EXISTS(TI_CC14XX_NODE)
#error "The board overlay must define the ti_cc14xx node"
#endif
static const struct device *const ti_cc14xx_dev = DEVICE_DT_GET(TI_CC14XX_NODE);

#define HAS_LED DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(led0))
#if HAS_LED
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#endif

static K_SEM_DEFINE(config_sem, 0, 1);
static K_SEM_DEFINE(cmd_store_complete_sem, 0, 1);
static K_SEM_DEFINE(stream_store_complete_sem, 0, 1);
static K_SEM_DEFINE(cmd_submit_complete_sem, 0, 1);
static K_SEM_DEFINE(time_sync_sem, 0, 1);

/* Set by a callback when the step that main() waits for fails */
static atomic_t step_failed;

static struct ti_cc14xx_req_cmd_store cmd_tx;
static atomic_t cnt_tx_packets;
static uint8_t tx_packet[TX_PACKET_LENGTH];

/* Written by time_sync_callback() before it gives time_sync_sem */
static uint64_t host_time_us;
static uint32_t trx_time_us;
static uint32_t sync_count;

#include "settings/rcl_settings.h"
#define RF_CONFIG_SIZE (LRF_mainRegConfig_byteCount)
#define RF_CONFIG_PTR  ((const uint8_t *)LRF_mainRegConfig)

static int wait_step(struct k_sem *sem, const char *what)
{
	if (k_sem_take(sem, STEP_TIMEOUT) != 0) {
		LOG_ERR("%s: no answer from the transceiver", what);
		return -ETIMEDOUT;
	}
	if (atomic_cas(&step_failed, 1, 0)) {
		LOG_ERR("%s failed", what);
		return -EIO;
	}
	return 0;
}

static void fail_step(struct k_sem *sem)
{
	atomic_set(&step_failed, 1);
	k_sem_give(sem);
}

static void general_callback(const struct device *dev, const void *ctx,
			     const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(request);
	ARG_UNUSED(user_data);

	if ((events & TI_CC14XX_EVT_NV_CORRUPT) != 0U) {
		LOG_ERR("TRX NV corrupt, erase it with CONFIG_SAMPLE_TI_CC14XX_ERASE_NV");
	}
	if ((events & TI_CC14XX_EVT_TRANSPORT_ERROR) != 0U) {
		LOG_ERR("TRX transport error, close and open the device again");
	}
}

/* Serves the NV erase, the configuration steps and the RF mode */
static void config_callback(const struct device *dev, const void *ctx,
			    const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		/* No record when the answer was lost on the link */
		if (request != NULL) {
			const struct ti_cc14xx_req_last_status *ls =
				(const struct ti_cc14xx_req_last_status *)request;

			LOG_ERR("Config error: req %u status %u", ls->req, ls->status);
		} else {
			LOG_ERR("Config error: transport");
		}
		fail_step(&config_sem);
		return;
	}

	k_sem_give(&config_sem);
}

static void transmit_callback(const struct device *dev, const void *ctx,
			      const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(user_data);

	/* Wake the step that waits for the failed request */
	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		const struct ti_cc14xx_req_last_status *ls =
			(const struct ti_cc14xx_req_last_status *)request;

		if (ls == NULL) {
			/* The answer was lost on the link: no step can complete */
			LOG_ERR("Transmit error: transport");
			fail_step(&cmd_store_complete_sem);
			fail_step(&stream_store_complete_sem);
			fail_step(&cmd_submit_complete_sem);
		} else {
			LOG_ERR("Transmit error: req %u status %u", ls->req, ls->status);
			if (ls->req == TI_CC14XX_REQ_CMD_STORE) {
				fail_step(&cmd_store_complete_sem);
			} else if (ls->req == TI_CC14XX_REQ_STREAM_STORE) {
				fail_step(&stream_store_complete_sem);
			} else {
				fail_step(&cmd_submit_complete_sem);
			}
		}
		return;
	}

	if (TI_CC14XX_EVT_CMD_STATUS & events) {
		const struct ti_cc14xx_req_cmd_status *cmd_status =
			(const struct ti_cc14xx_req_cmd_status *)request;

		if (cmd_status->status != TI_CC14XX_CMD_STATUS_FINISHED) {
			LOG_WRN("TX command exited unexpectedly with status 0x%02x",
				cmd_status->status);
			fail_step(&cmd_submit_complete_sem);
			return;
		}

		k_sem_give(&cmd_submit_complete_sem);

		LOG_INF("TX packet #%ld sent", atomic_inc(&cnt_tx_packets) + 1);
	}

	if (TI_CC14XX_EVT_CMD_STORE_COMPLETE & events) {
		k_sem_give(&cmd_store_complete_sem);
	}

	if (TI_CC14XX_EVT_STREAM_STORE_COMPLETE & events) {
		k_sem_give(&stream_store_complete_sem);
	}
}

static void time_sync_callback(const struct device *dev, const void *ctx,
			       const struct ti_cc14xx_req *request, uint64_t events,
			       void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		LOG_ERR("Time sync error%s", (request == NULL) ? ": transport" : "");
		fail_step(&time_sync_sem);
		return;
	}

	/* The TRX samples its time at this CS deassert */
	if (TI_CC14XX_EVT_CAPTURE_HOST_TIME & events) {
		host_time_us = k_ticks_to_us_near64(k_uptime_ticks());
	}

	if (TI_CC14XX_EVT_RECEIVED_TRX_TIME & events) {
		const struct ti_cc14xx_req_last_status *ls =
			(const struct ti_cc14xx_req_last_status *)request;

		if (ls->header.len < sizeof(*ls) + sizeof(trx_time_us)) {
			LOG_ERR("Time sync answer too short");
			fail_step(&time_sync_sem);
			return;
		}
		memcpy(&trx_time_us, ls->params, sizeof(trx_time_us));
		sync_count++;

		/*
		 * The TRX time is 32 bits wide and wraps every 71.6 minutes, so the
		 * offset is taken modulo 2^32: a wrap does not show up as drift.
		 */
		LOG_INF("Time sync #%u: TRX time=%u us, Host time=%llu us, Offset=%d us",
			sync_count, trx_time_us, host_time_us,
			(int32_t)((uint32_t)host_time_us - trx_time_us));
#if HAS_LED
		(void)gpio_pin_toggle_dt(&led);
#endif
		k_sem_give(&time_sync_sem);
	}
}

static int time_sync(void)
{
	int ret;

	ret = ti_cc14xx_start_time_sync(ti_cc14xx_dev, time_sync_callback);
	if (ret != 0) {
		LOG_ERR("Failed to start time sync: %d", ret);
		return ret;
	}
	return wait_step(&time_sync_sem, "Time sync");
}

static int configure_device(void)
{
	struct ti_cc14xx_device_config dev_cfg = {0};
	int ret;

	/*
	 * The TRX boots on its internal RC oscillator and fails radio commands
	 * until the host selects the crystal or the TCXO. The DIO setup matches
	 * the RF switch of the BP-EM-CC1407P-SE.
	 */
	dev_cfg.dio_config.dio0 = TI_CC14XX_DIO0_INPUT_TRIGGER;
	dev_cfg.dio_config.dio2 = TI_CC14XX_DIO2_HIGH_PA;
	dev_cfg.dio_config.dio3 = TI_CC14XX_DIO3_LOW_PA_AND_LNA;
	dev_cfg.dio_config.dio4 = TI_CC14XX_DIO4_RF_TRACE;
	dev_cfg.dio_config.dio5 = TI_CC14XX_DIO5_HIGH_Z;
	dev_cfg.dio_config.dio6 = TI_CC14XX_DIO6_HIGH_Z;
	dev_cfg.dio_config.dio7 = TI_CC14XX_DIO7_HIGH_Z;
	dev_cfg.clock_config = SAMPLE_CLOCK_SOURCE;
	dev_cfg.voltage_config = TI_CC14XX_VOLTAGE_DCDC;
	dev_cfg.power_mode.dwell_time_us = 0;
	dev_cfg.power_mode.power_policy = TI_CC14XX_POWER_POLICY_STANDBY_DISALLOW;
	dev_cfg.power_mode.flash_policy = TI_CC14XX_FLASH_POLICY_DISABLE_IN_IDLE;
	dev_cfg.rf_mode = TI_CC14XX_RF_MODE_PROP_FSK;
	dev_cfg.clock_settings.q1_cap = XOSC_CAP_TRIM;
	dev_cfg.clock_settings.q2_cap = XOSC_CAP_TRIM;
	dev_cfg.clock_settings.xtal_iref = XOSC_IREF;
	dev_cfg.clock_settings.tcxo_type = TI_CC14XX_TCXO_CLIPPED_SINE;
	dev_cfg.clock_settings.tcxo_wait_delay = TCXO_WAIT_DELAY;

	if (dev_cfg.clock_config == TI_CC14XX_CLOCK_TCXO) {
		dev_cfg.dio_config.dio7 = TI_CC14XX_DIO7_TCXO_EN;
	}

	LOG_INF("Storing device config (clock source %u)...", dev_cfg.clock_config);
	ret = ti_cc14xx_store_device_config(ti_cc14xx_dev, &dev_cfg, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to store device config: %d", ret);
		return ret;
	}
	ret = wait_step(&config_sem, "Device config store");
	if (ret != 0) {
		return ret;
	}

	ret = ti_cc14xx_persist_device_config(ti_cc14xx_dev, true, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to persist device config: %d", ret);
		return ret;
	}
	return wait_step(&config_sem, "Device config persist");
}

static int load_phy_config(void)
{
	int ret;

	ret = ti_cc14xx_store_config(ti_cc14xx_dev, RF_CONFIG_ID, RF_CONFIG_PTR, RF_CONFIG_SIZE,
				     RF_CONFIG_REFERENCE, false, config_callback,
				     TI_CC14XX_EVT_CONFIG_STORE_COMPLETE |
					     TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE);
	if (ret == -EALREADY) {
		/* After the reset done by open, only persisted configurations remain */
		LOG_INF("PHY configuration already persisted on the TRX");
		return 0;
	}
	if (ret != 0) {
		LOG_ERR("Failed to store PHY config: %d", ret);
		return ret;
	}
	ret = wait_step(&config_sem, "PHY config store");
	if (ret != 0) {
		return ret;
	}
	LOG_INF("PHY configuration loaded");

	ret = ti_cc14xx_persist_config(ti_cc14xx_dev, RF_CONFIG_ID);
	if (ret != 0) {
		LOG_ERR("Failed to persist PHY config: %d", ret);
		return ret;
	}
	ret = wait_step(&config_sem, "PHY config persist");
	if (ret != 0) {
		return ret;
	}
	LOG_INF("Configuration persisted");
	return 0;
}

int main(void)
{
	int ret;

	LOG_INF("TI CC14XX Time Sync Sample Application");

	if (!device_is_ready(ti_cc14xx_dev)) {
		LOG_ERR("TI CC14XX device not ready");
		return 0;
	}

#if HAS_LED
	if (!gpio_is_ready_dt(&led)) {
		LOG_ERR("LED GPIO device not ready");
		return 0;
	}

	ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("Failed to configure LED GPIO: %d", ret);
		return 0;
	}
#endif

	ret = ti_cc14xx_open(ti_cc14xx_dev, general_callback, NULL);
	if (ret != 0) {
		LOG_ERR("Failed to open the transceiver: %d", ret);
		return 0;
	}
	LOG_INF("Transceiver opened");

#if defined(CONFIG_SAMPLE_TI_CC14XX_ERASE_NV)
	ret = ti_cc14xx_erase_nv(ti_cc14xx_dev, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to erase NV: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "NV erase") != 0) {
		return 0;
	}
	LOG_INF("NV erased");
#endif

	if (configure_device() != 0) {
		return 0;
	}

	ret = ti_cc14xx_set_rf_mode(ti_cc14xx_dev, TI_CC14XX_RF_MODE_PROP_FSK, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to set RF mode: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "RF mode set") != 0) {
		return 0;
	}
	LOG_INF("RF mode set to PropFSK");

	if (load_phy_config() != 0) {
		return 0;
	}

	cmd_tx.slot = TX_CMD_SLOT;
	cmd_tx.cmd_id = TI_CC14XX_RADIO_CMD_TRANSMIT;
	cmd_tx.enable_on_true = false;
	cmd_tx.enable_on_false = false;
	cmd_tx.enable_on_compare = false;
	cmd_tx.trigger = TI_CC14XX_TRIGGER_IMMEDIATE;
	cmd_tx.conflict_policy = TI_CC14XX_CONFLICT_POLITE;
	cmd_tx.allow_delay = true;
	cmd_tx.params.tx.phy0.config_id = RF_CONFIG_ID;
	cmd_tx.params.tx.phy0.option_mask = TRX_PHY_FEATURE_WHITENING_DISABLED;
	cmd_tx.params.tx.pa = TI_CC14XX_TX_PA_LOW;
	cmd_tx.params.tx.stream_id = TX_STREAM_ID;
	cmd_tx.params.tx.frequency = TX_FREQUENCY_KHZ;
	cmd_tx.params.tx.modem = TI_CC14XX_MODEM_FSK;
	cmd_tx.params.tx.power.dbm = TX_POWER_DBM;
	cmd_tx.params.tx.power.fraction = 0U;

	ret = ti_cc14xx_store_cmds(ti_cc14xx_dev, &cmd_tx, 1U, NULL, transmit_callback,
				   TI_CC14XX_EVT_CMD_STATUS | TI_CC14XX_EVT_CMD_STORE_COMPLETE);
	if (ret != 0) {
		LOG_ERR("Failed to store TX command: %d", ret);
		return 0;
	}
	if (wait_step(&cmd_store_complete_sem, "TX command store") != 0) {
		return 0;
	}
	LOG_INF("TX command stored");

	LOG_INF("Starting TX scheduling every %u ms with periodic time sync", TX_INTERVAL_MS);

	if (time_sync() != 0) {
		return 0;
	}

	tx_packet[0] = TX_PAYLOAD_LENGTH;
	uint32_t next_tx_time_us = trx_time_us + TX_INTERVAL_US;
	uint32_t sync_tx_count = 0U;

	for (;;) {
		for (size_t i = 0; i < TX_PAYLOAD_LENGTH; i++) {
			tx_packet[TX_PACKET_HEADER_LENGTH + i] =
				(uint8_t)(atomic_get(&cnt_tx_packets) + i);
		}

		ret = ti_cc14xx_store_stream(ti_cc14xx_dev, TX_STREAM_ID, tx_packet,
					     sizeof(tx_packet), TI_CC14XX_RETENTION_FLUSH_NEVER,
					     transmit_callback,
					     TI_CC14XX_EVT_STREAM_STORE_COMPLETE);
		if (ret != 0) {
			LOG_ERR("Failed to store stream: %d", ret);
			break;
		}
		/*
		 * A step that times out or fails is not cancelled on the transceiver,
		 * so a late answer could match the next attempt. Stop instead.
		 */
		if (wait_step(&stream_store_complete_sem, "Stream store") != 0) {
			break;
		}

		/* Start the next packet at an absolute TRX time */
		cmd_tx.trigger = TI_CC14XX_TRIGGER_TIME_ABSOLUTE;
		cmd_tx.trigger_param = next_tx_time_us;

		ret = ti_cc14xx_store_cmds(ti_cc14xx_dev, &cmd_tx, 1U, NULL, transmit_callback,
					   TI_CC14XX_EVT_CMD_STATUS |
						   TI_CC14XX_EVT_CMD_STORE_COMPLETE);
		if (ret != 0) {
			LOG_ERR("Failed to store TX command: %d", ret);
			break;
		}
		if (wait_step(&cmd_store_complete_sem, "TX command store") != 0) {
			break;
		}

		ret = ti_cc14xx_submit_cmd(ti_cc14xx_dev, TX_CMD_SLOT);
		if (ret != 0) {
			LOG_ERR("Failed to submit TX command: %d", ret);
			break;
		}
		if (wait_step(&cmd_submit_complete_sem, "TX command") != 0) {
			break;
		}

		next_tx_time_us += TX_INTERVAL_US;

		if (++sync_tx_count >= TX_PER_SYNC) {
			sync_tx_count = 0U;
			if (time_sync() != 0) {
				break;
			}
		}
	}

	LOG_ERR("TX stopped");
	return 0;
}
