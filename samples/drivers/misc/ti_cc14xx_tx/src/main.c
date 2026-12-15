/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/logging/log.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define TX_PAYLOAD_LENGTH  76U
#define TX_PACKET_LENGTH   (sizeof(union ti_cc14xx_payload_hdr) + TX_PAYLOAD_LENGTH)
#define PACKET_INTERVAL_MS 500

#define TX_CMD_SLOT  0U
#define TX_STREAM_ID 0U
#define RF_CONFIG_ID 1U

/* Any value works: the driver skips a store whose reference is already on the TRX */
#define FE_CONFIG_REFERENCE 0xFEFEFEFEU
#define RF_CONFIG_REFERENCE 0xF000000DU

/* Channel of the exported PHY, see src/settings/README.md */
#define TX_FREQUENCY_KHZ 920600U
/* Inside the power table of the low-power PA */
#define TX_POWER_DBM     10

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

/* Set by a callback when the step that main() waits for fails */
static atomic_t step_failed;

static struct ti_cc14xx_req_cmd_store cmd_tx;
static uint32_t cnt_tx_packets;

/* Aligned for the PHY header union */
static uint8_t tx_packet[TX_PACKET_LENGTH] __aligned(4) = {
	0,  0,  0,  0, /* PHY header, filled in by main() */
	75, 74, 73, 72, 71, 70, 69, 68, 67, 66, 65, 64, 63, 62, 61, 60, 59, 58, 57,
	56, 55, 54, 53, 52, 51, 50, 49, 48, 47, 46, 45, 44, 43, 42, 41, 40, 39, 38,
	37, 36, 35, 34, 33, 32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19,
	18, 17, 16, 15, 14, 13, 12, 11, 10, 9,  8,  7,  6,  5,  4,  3,  2,  1,  0,
};

#include "settings/rcl_settings_wisun.h"
#define RF_CONFIG_SIZE (LRF_mainRegConfig_wisun_byteCount)
#define RF_CONFIG_PTR  ((const uint8_t *)LRF_mainRegConfig_wisun)
#define FE_CONFIG_SIZE (LRF_frontendRegConfig_wisun_byteCount)
#define FE_CONFIG_PTR  ((const uint8_t *)LRF_frontendRegConfig_wisun)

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

static void config_callback(const struct device *dev, const void *ctx,
			    const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(request);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		LOG_ERR("Config store error");
		fail_step(&config_sem);
		return;
	}

	if (TI_CC14XX_EVT_NV_ERASE_COMPLETE & events) {
		LOG_DBG("NV erase complete");
		k_sem_give(&config_sem);
	}

	if (TI_CC14XX_EVT_CONFIG_STORE_COMPLETE & events) {
		LOG_DBG("Config store complete");
		k_sem_give(&config_sem);
	}

	if (TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE & events) {
		LOG_DBG("Config persist complete");
		k_sem_give(&config_sem);
	}
}

static void devcfg_callback(const struct device *dev, const void *ctx,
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

			LOG_ERR("Device config error: req %u status %u", ls->req, ls->status);
		}
		fail_step(&config_sem);
		return;
	}
	if (TI_CC14XX_EVT_DEVICE_CONFIG_STORE_COMPLETE & events) {
		LOG_DBG("Device config store complete");
	}
	if (TI_CC14XX_EVT_DEVICE_CONFIG_PERSIST_COMPLETE & events) {
		LOG_DBG("Device config persist complete");
	}
	k_sem_give(&config_sem);
}

static void rfmode_callback(const struct device *dev, const void *ctx,
			    const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(request);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		LOG_ERR("RF mode set error");
		fail_step(&config_sem);
		return;
	}

	if (TI_CC14XX_EVT_SET_RF_MODE_COMPLETE & events) {
		LOG_DBG("RF mode set complete");
		k_sem_give(&config_sem);
	}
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
			LOG_WRN("TX command exited unexpectedly with status %d",
				cmd_status->status);
			fail_step(&cmd_submit_complete_sem);
			return;
		}

		k_sem_give(&cmd_submit_complete_sem);

#if HAS_LED
		(void)gpio_pin_toggle_dt(&led);
#endif
		cnt_tx_packets++;
		LOG_INF("TX packet #%u sent successfully", cnt_tx_packets);
	}

	if (TI_CC14XX_EVT_CMD_STORE_COMPLETE & events) {
		LOG_DBG("Command store complete");
		k_sem_give(&cmd_store_complete_sem);
	}

	if (TI_CC14XX_EVT_STREAM_STORE_COMPLETE & events) {
		LOG_DBG("Stream store complete");
		k_sem_give(&stream_store_complete_sem);
	}
}

int main(void)
{
	int ret;

	LOG_INF("TI CC14XX RF Packet TX Sample");

	if (!device_is_ready(ti_cc14xx_dev)) {
		LOG_ERR("TI CC14XX device not ready");
		return 0;
	}

	LOG_INF("TI CC14XX device is ready");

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
	LOG_INF("LED configured successfully");
#endif

	ret = ti_cc14xx_open(ti_cc14xx_dev, general_callback, NULL);
	if (ret != 0) {
		LOG_ERR("Failed to open the transceiver: %d", ret);
		return 0;
	}
	LOG_INF("Transceiver opened");

#if defined(CONFIG_SAMPLE_TI_CC14XX_ERASE_NV)
	LOG_INF("Erasing NV...");
	ret = ti_cc14xx_erase_nv(ti_cc14xx_dev, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to erase NV: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "NV erase") != 0) {
		return 0;
	}
	LOG_INF("NV erased successfully");
#endif

	/*
	 * The TRX boots on its internal RC oscillator and fails radio commands
	 * until the host selects the crystal or the TCXO. The DIO setup matches
	 * the RF switch of the BP-EM-CC1407P-SE.
	 */
	struct ti_cc14xx_device_config dev_cfg = {0};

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
	dev_cfg.rf_mode = TI_CC14XX_RF_MODE_SUN;
	dev_cfg.clock_settings.q1_cap = XOSC_CAP_TRIM;
	dev_cfg.clock_settings.q2_cap = XOSC_CAP_TRIM;
	dev_cfg.clock_settings.xtal_iref = XOSC_IREF;
	dev_cfg.clock_settings.tcxo_type = TI_CC14XX_TCXO_CLIPPED_SINE;
	dev_cfg.clock_settings.tcxo_wait_delay = TCXO_WAIT_DELAY;

	if (dev_cfg.clock_config == TI_CC14XX_CLOCK_TCXO) {
		dev_cfg.dio_config.dio7 = TI_CC14XX_DIO7_TCXO_EN;
	}
	LOG_INF("Storing device config (clock source %u, %u bytes)...", dev_cfg.clock_config,
		(unsigned int)sizeof(struct ti_cc14xx_req_device_config_store));
	ret = ti_cc14xx_store_device_config(ti_cc14xx_dev, &dev_cfg, devcfg_callback);
	if (ret != 0) {
		LOG_ERR("Failed to store device config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "Device config store") != 0) {
		return 0;
	}
	LOG_INF("Persisting device config...");
	ret = ti_cc14xx_persist_device_config(ti_cc14xx_dev, true, devcfg_callback);
	if (ret != 0) {
		LOG_ERR("Failed to persist device config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "Device config persist") != 0) {
		return 0;
	}
	LOG_INF("Device config done");

	LOG_INF("Setting RF mode to Wi-SUN...");
	ret = ti_cc14xx_set_rf_mode(ti_cc14xx_dev, TI_CC14XX_RF_MODE_SUN, rfmode_callback);
	if (ret != 0) {
		LOG_ERR("Failed to set RF mode: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "RF mode set") != 0) {
		return 0;
	}
	LOG_INF("RF mode set to Wi-SUN successfully");

	/* The front-end configuration holds the PA power tables */
	LOG_INF("Loading front-end configuration (%u bytes)...", FE_CONFIG_SIZE);
	ret = ti_cc14xx_store_config(ti_cc14xx_dev, TI_CC14XX_CONFIG_ID_FRONTEND, FE_CONFIG_PTR,
				     FE_CONFIG_SIZE, FE_CONFIG_REFERENCE, true, config_callback,
				     TI_CC14XX_EVT_CONFIG_STORE_COMPLETE |
					     TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE);
	if (ret != 0) {
		LOG_ERR("Failed to store FE config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "FE config store") != 0) {
		return 0;
	}
	ret = ti_cc14xx_persist_config(ti_cc14xx_dev, TI_CC14XX_CONFIG_ID_FRONTEND);
	if (ret != 0) {
		LOG_ERR("Failed to persist FE config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "FE config persist") != 0) {
		return 0;
	}
	LOG_INF("Front-end configuration loaded");

	LOG_INF("Loading Wi-SUN PHY configuration (%u bytes)...", RF_CONFIG_SIZE);
	ret = ti_cc14xx_store_config(ti_cc14xx_dev, RF_CONFIG_ID, RF_CONFIG_PTR, RF_CONFIG_SIZE,
				     RF_CONFIG_REFERENCE, true, config_callback,
				     TI_CC14XX_EVT_CONFIG_STORE_COMPLETE |
					     TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE);
	if (ret != 0) {
		LOG_ERR("Failed to store PHY config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "PHY config store") != 0) {
		return 0;
	}
	LOG_INF("PHY configuration loaded successfully");

	LOG_INF("Persisting configuration...");
	ret = ti_cc14xx_persist_config(ti_cc14xx_dev, RF_CONFIG_ID);
	if (ret != 0) {
		LOG_ERR("Failed to persist config: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "PHY config persist") != 0) {
		return 0;
	}
	LOG_INF("Configuration persisted successfully");

	LOG_INF("Creating TX command...");
	cmd_tx.slot = TX_CMD_SLOT;
	cmd_tx.cmd_id = TI_CC14XX_RADIO_CMD_TRANSMIT;
	cmd_tx.enable_on_true = false;
	cmd_tx.enable_on_false = false;
	cmd_tx.enable_on_compare = false;
	cmd_tx.trigger = TI_CC14XX_TRIGGER_IMMEDIATE;
	cmd_tx.conflict_policy = TI_CC14XX_CONFLICT_ALWAYS_INTERRUPT;
	cmd_tx.allow_delay = false;
	cmd_tx.params.tx.phy0.config_id = RF_CONFIG_ID;
	cmd_tx.params.tx.phy0.option_mask = TRX_PHY_FEATURE_FSK_MODE_2B_WISUN;
	cmd_tx.params.tx.pa = TI_CC14XX_TX_PA_LOW;
	cmd_tx.params.tx.stream_id = TX_STREAM_ID;
	cmd_tx.params.tx.frequency = TX_FREQUENCY_KHZ;
	cmd_tx.params.tx.modem = TI_CC14XX_MODEM_FSK;
	cmd_tx.params.tx.power.dbm = TX_POWER_DBM;
	cmd_tx.params.tx.power.fraction = 0U;

	ret = ti_cc14xx_store_cmds(ti_cc14xx_dev, &cmd_tx, 1U, NULL, transmit_callback,
				   TI_CC14XX_EVT_CMD_STATUS | TI_CC14XX_EVT_CMD_STORE_COMPLETE |
					   TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE);
	if (ret != 0) {
		LOG_ERR("Failed to store TX command: %d", ret);
		return 0;
	}
	if (wait_step(&cmd_store_complete_sem, "TX command store") != 0) {
		return 0;
	}
	LOG_INF("TX command stored successfully");

	union ti_cc14xx_payload_hdr *hdr = (union ti_cc14xx_payload_hdr *)tx_packet;

	if (cmd_tx.params.tx.modem == TI_CC14XX_MODEM_FSK) {
		hdr->sunfsk.length = TX_PAYLOAD_LENGTH;
		hdr->sunfsk.modulation = TI_CC14XX_MODULATION_FSK;
		hdr->sunfsk.mode_switch = 0U;
		hdr->sunfsk.fcs_mode = 0U;
		hdr->sunfsk.whitening = 1U;
	} else if (cmd_tx.params.tx.modem == TI_CC14XX_MODEM_OFDM) {
		hdr->ofdm.length = TX_PAYLOAD_LENGTH;
		hdr->ofdm.modulation = TI_CC14XX_MODULATION_OFDM;
		hdr->ofdm.rate = TI_CC14XX_SUN_OFDM_MCS6;
		hdr->ofdm.scrambler = 0U;
		hdr->ofdm.new_phy_id = 0U;
	} else {
		LOG_ERR("Unsupported modem type");
		return 0;
	}

	LOG_INF("Starting TX packet transmission loop...");
	LOG_INF("Transmitting on frequency %u kHz", cmd_tx.params.tx.frequency);

	for (;;) {
		k_sleep(K_MSEC(PACKET_INTERVAL_MS));

		ret = ti_cc14xx_store_stream(
			ti_cc14xx_dev, TX_STREAM_ID, tx_packet, sizeof(tx_packet),
			TI_CC14XX_RETENTION_FLUSH_STREAMING, transmit_callback,
			TI_CC14XX_EVT_LAST_STATUS_ERROR | TI_CC14XX_EVT_STREAM_STORE_COMPLETE);
		if (ret != 0) {
			LOG_ERR("Failed to store stream: %d", ret);
			if (ret == -ENETDOWN) {
				/* The link is lost until the device is closed and opened */
				break;
			}
			continue;
		}
		/*
		 * A step that times out or fails is not cancelled on the transceiver,
		 * so a late answer could match the next attempt. Stop instead.
		 */
		if (wait_step(&stream_store_complete_sem, "Stream store") != 0) {
			break;
		}

		ret = ti_cc14xx_submit_cmd(ti_cc14xx_dev, TX_CMD_SLOT);
		if (ret != 0) {
			LOG_ERR("Failed to submit TX command: %d", ret);
			if (ret == -ENETDOWN) {
				/* The link is lost until the device is closed and opened */
				break;
			}
			continue;
		}
		if (wait_step(&cmd_submit_complete_sem, "TX command") != 0) {
			break;
		}
	}

	LOG_ERR("TX stopped");
	return 0;
}
