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

/* The TRX appends the RSSI and a timestamp to every received packet */
#define RSSI_SIZE_BYTES      1U
#define TIMESTAMP_SIZE_BYTES 4U

#define RX_PAYLOAD_LENGTH 76U
#define RX_PACKET_LENGTH                                                                           \
	(sizeof(union ti_cc14xx_payload_hdr) + RX_PAYLOAD_LENGTH + RSSI_SIZE_BYTES +               \
	 TIMESTAMP_SIZE_BYTES)

#define RX_CMD_SLOT  0U
#define RX_STREAM_ID 0U
#define RF_CONFIG_ID 1U

/*
 * Identifies the content of the settings table: the driver skips a store whose
 * reference is already on the TRX. The TX sample's Wi-SUN table differs.
 */
#define RF_CONFIG_REFERENCE 0x715A0001U

/* The frequency of the ti_cc14xx_tx sample */
#define RX_FREQUENCY_KHZ 920600U

/* Clock defaults of the transceiver firmware for the BP-EM-CC1407P-SE */
#define XOSC_CAP_TRIM   0x23U
#define XOSC_IREF       5U
/* 2 ms, in 16 us units */
#define TCXO_WAIT_DELAY 125U

/* TI_CC14XX_CLOCK_XOSC for a crystal, TI_CC14XX_CLOCK_TCXO for a TCXO */
#ifndef SAMPLE_CLOCK_SOURCE
#define SAMPLE_CLOCK_SOURCE TI_CC14XX_CLOCK_XOSC
#endif

#define STEP_TIMEOUT    K_SECONDS(5)
#define REPORT_INTERVAL K_SECONDS(5)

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
static K_SEM_DEFINE(cmd_submit_complete_sem, 0, 1);
/* Given when the RX command ends or the stream fails */
static K_SEM_DEFINE(rx_stopped_sem, 0, 1);

/* Set by a callback when the step that main() waits for fails */
static atomic_t step_failed;

static struct ti_cc14xx_req_cmd_store cmd_rx;
static atomic_t cnt_rx_packets;
static uint8_t rx_buffer[RX_PACKET_LENGTH];
/* A part of the packet being received did not fit; only the stream callback uses it */
static bool rx_overflow;

#include "settings/rcl_settings_wisun.h"
#define RF_CONFIG_SIZE (LRF_mainRegConfig_wisun_byteCount)
#define RF_CONFIG_PTR  ((const uint8_t *)LRF_mainRegConfig_wisun)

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
		/* The RX command has no answer pending that would report it */
		fail_step(&rx_stopped_sem);
	}
}

/* Serves the NV erase, the configuration steps, the RF mode and the DIO setup */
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

static void rx_cmd_callback(const struct device *dev, const void *ctx,
			    const struct ti_cc14xx_req *request, uint64_t events, void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(ctx);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		const struct ti_cc14xx_req_last_status *ls =
			(const struct ti_cc14xx_req_last_status *)request;

		if (ls == NULL) {
			/* The answer was lost on the link: no step can complete */
			LOG_ERR("RX command error: transport");
			fail_step(&cmd_store_complete_sem);
			fail_step(&cmd_submit_complete_sem);
			fail_step(&rx_stopped_sem);
		} else {
			LOG_ERR("RX command error: req %u status %u", ls->req, ls->status);
			if (ls->req == TI_CC14XX_REQ_CMD_STORE) {
				fail_step(&cmd_store_complete_sem);
			} else {
				fail_step(&cmd_submit_complete_sem);
			}
		}
		return;
	}

	if (TI_CC14XX_EVT_CMD_STORE_COMPLETE & events) {
		k_sem_give(&cmd_store_complete_sem);
	}

	if (TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE & events) {
		k_sem_give(&cmd_submit_complete_sem);
	}

	/* The command repeats, so a status means that RX stopped */
	if (TI_CC14XX_EVT_CMD_STATUS & events) {
		const struct ti_cc14xx_req_cmd_status *cs =
			(const struct ti_cc14xx_req_cmd_status *)request;

		if (request->header.len >= sizeof(*cs) + sizeof(struct ti_cc14xx_cmd_status_rx)) {
			struct ti_cc14xx_cmd_status_rx rx;

			memcpy(&rx, cs->params, sizeof(rx));
			LOG_ERR("RX command ended: status 0x%02x, %u sync, %u CRC OK", cs->status,
				rx.num_sync, rx.num_crc_ok);
		} else {
			LOG_ERR("RX command ended: status 0x%02x", cs->status);
		}
		fail_step(&rx_stopped_sem);
	}
}

static void rx_stream_callback(const struct device *dev, const void *ctx,
			       const struct ti_cc14xx_req *request, uint64_t events,
			       void *user_data)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(user_data);

	if (TI_CC14XX_EVT_LAST_STATUS_ERROR & events) {
		LOG_ERR("RX stream error%s", (request == NULL) ? ": transport" : "");
		fail_step(&rx_stopped_sem);
		return;
	}

	if (TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED & events) {
		/* The TRX dropped the packet, after a CRC failure: the next one starts clean */
		rx_overflow = false;
	}

	if (TI_CC14XX_EVT_STREAM_STORE_OVERFLOW & events) {
		LOG_WRN("RX packet does not fit the buffer, dropped");
		/* Skip the rest of this packet, unless this part is also its last */
		rx_overflow = (TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED & events) == 0U;
		return;
	}
	if ((TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED & events) && rx_overflow) {
		/* The end of a packet whose start was dropped: the buffer has no header */
		rx_overflow = false;
		return;
	}

	if ((TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED & events) && (ctx != NULL)) {
		/*
		 * +----------+---------+----------+----------------+
		 * | hdr (4B) | payload | rssi(1B) | timestamp (4B) |
		 * +----------+---------+----------+----------------+
		 */
		const uint8_t *data = ctx;
		union ti_cc14xx_payload_hdr hdr;
		int8_t rssi;

		memcpy(&hdr, data, sizeof(hdr));
		if (hdr.length > RX_PAYLOAD_LENGTH) {
			LOG_WRN("RX packet length %u too long", hdr.length);
			return;
		}
		memcpy(&rssi, &data[sizeof(hdr) + hdr.length], sizeof(rssi));

#if HAS_LED
		(void)gpio_pin_toggle_dt(&led);
#endif
		LOG_INF("RX packet #%ld - RSSI: %d dBm", atomic_inc(&cnt_rx_packets) + 1, rssi);
	}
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
	dev_cfg.rf_mode = TI_CC14XX_RF_MODE_SUN;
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

	ret = ti_cc14xx_persist_config(ti_cc14xx_dev, RF_CONFIG_ID);
	if (ret != 0) {
		LOG_ERR("Failed to persist PHY config: %d", ret);
		return ret;
	}
	return wait_step(&config_sem, "PHY config persist");
}

int main(void)
{
	int ret;

	LOG_INF("TI CC14XX RX Sample Application");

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

	LOG_INF("TI CC14XX device is ready");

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

	ret = ti_cc14xx_set_rf_mode(ti_cc14xx_dev, TI_CC14XX_RF_MODE_SUN, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to set RF mode: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "RF mode set") != 0) {
		return 0;
	}

	const struct ti_cc14xx_dio_config dio_cfg = {
		.dio0 = TI_CC14XX_DIO0_UNCHANGED,
		.dio2 = TI_CC14XX_DIO2_UNCHANGED,
		.dio3 = TI_CC14XX_DIO3_UNCHANGED,
		.dio4 = TI_CC14XX_DIO4_UNCHANGED,
		.dio5 = TI_CC14XX_DIO5_UNCHANGED,
		.dio6 = TI_CC14XX_DIO6_UNCHANGED,
		.dio7 = TI_CC14XX_DIO7_UNCHANGED,
	};

	ret = ti_cc14xx_dio_setup(ti_cc14xx_dev, &dio_cfg, config_callback);
	if (ret != 0) {
		LOG_ERR("Failed to set up the DIOs: %d", ret);
		return 0;
	}
	if (wait_step(&config_sem, "DIO setup") != 0) {
		return 0;
	}

	if (load_phy_config() != 0) {
		return 0;
	}
	LOG_INF("Configuration loaded successfully");

	cmd_rx.slot = RX_CMD_SLOT;
	cmd_rx.cmd_id = TI_CC14XX_RADIO_CMD_RECEIVE;
	cmd_rx.enable_on_true = false;
	cmd_rx.enable_on_false = false;
	cmd_rx.enable_on_compare = false;
	cmd_rx.trigger = TI_CC14XX_TRIGGER_IMMEDIATE;
	cmd_rx.conflict_policy = TI_CC14XX_CONFLICT_ALWAYS_INTERRUPT;
	cmd_rx.allow_delay = false;
	cmd_rx.params.rx.phy0.config_id = RF_CONFIG_ID;
	cmd_rx.params.rx.phy0.option_mask = TRX_PHY_FEATURE_FSK_MODE_2B_WISUN;
	cmd_rx.params.rx.stream_id = RX_STREAM_ID;
	cmd_rx.params.rx.frequency = RX_FREQUENCY_KHZ;
	cmd_rx.params.rx.modem = TI_CC14XX_MODEM_FSK;
	cmd_rx.params.rx.enable_mdr = false;
	cmd_rx.params.rx.stream_early = true;
	cmd_rx.params.rx.timeout = 0U;
	cmd_rx.params.rx.repeat = true;
	cmd_rx.params.rx.search_strategy = TI_CC14XX_RX_SEARCH_SYNC;

	ret = ti_cc14xx_register_rx_stream(
		ti_cc14xx_dev, RX_STREAM_ID, rx_buffer, sizeof(rx_buffer), rx_stream_callback,
		TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED | TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED);
	if (ret != 0) {
		LOG_ERR("Failed to register the RX stream: %d", ret);
		return 0;
	}

	LOG_INF("Starting RX operation...");

	ret = ti_cc14xx_store_cmds(ti_cc14xx_dev, &cmd_rx, 1U, &cmd_rx, rx_cmd_callback,
				   TI_CC14XX_EVT_CMD_STATUS | TI_CC14XX_EVT_CMD_STORE_COMPLETE |
					   TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE);
	if (ret != 0) {
		LOG_ERR("Failed to store the RX command: %d", ret);
		return 0;
	}
	if (wait_step(&cmd_store_complete_sem, "RX command store") != 0) {
		return 0;
	}
	if (wait_step(&cmd_submit_complete_sem, "RX command submit") != 0) {
		return 0;
	}

	LOG_INF("RX command started on %u kHz - listening for packets...", RX_FREQUENCY_KHZ);

	/* RX repeats until the command ends or fails */
	while (k_sem_take(&rx_stopped_sem, REPORT_INTERVAL) != 0) {
		LOG_INF("Total packets received: %ld", atomic_get(&cnt_rx_packets));
	}

	LOG_ERR("RX stopped");
	return 0;
}
