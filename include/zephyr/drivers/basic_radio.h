/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Public Basic Radio driver API
 */
#ifndef ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_H_
#define ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_H_

/**
 * @brief Basic Radio APIs
 * @defgroup basic_radio_api Basic Radio APIs
 * @ingroup io_interfaces
 * @{
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Optional radio capabilities, bitmask in basic_radio_caps::flags. */
enum basic_radio_capability {
	/** Scheduled operations (absolute start time). */
	BASIC_RADIO_CAP_SCHED = BIT(0),
	/** Continuous wave (tone) transmission. */
	BASIC_RADIO_CAP_TONE = BIT(1),
	/** Graceful stop (finish the current frame). */
	BASIC_RADIO_CAP_STOP_GRACEFUL = BIT(2),
};

/** @brief Stop mode for basic_radio_stop(). */
enum basic_radio_stop_mode {
	/** Cancel a scheduled start only, no effect on a running operation. */
	BASIC_RADIO_STOP_DESCHEDULE = 0,
	/**
	 * Finish the frame in progress, then stop: TX ends after the packet
	 * being sent, RX after the packet being received, if any. A tone
	 * stops immediately.
	 */
	BASIC_RADIO_STOP_GRACEFUL = 1,
	/** Stop immediately. */
	BASIC_RADIO_STOP_ABORT = 2,
};

/** @brief Event types reported to basic_radio_callback_t. */
enum basic_radio_evt_type {
	/** Transmission finished, final event of basic_radio_send_async(). */
	BASIC_RADIO_EVT_TX_DONE = 0,
	/** Packet received during basic_radio_recv_async(). */
	BASIC_RADIO_EVT_RX_PKT = 1,
	/** Reception stopped, final event of basic_radio_recv_async(). */
	BASIC_RADIO_EVT_RX_DONE = 2,
	/** Tone ended, final event of basic_radio_tone_async(). */
	BASIC_RADIO_EVT_TONE_DONE = 3,
};

/**
 * @brief Opaque PHY object.
 *
 * A PHY object fully defines the waveform and frame format the radio uses:
 * modulation, data rate, preamble, sync word length, length field, CRC and
 * coding. Its type is defined by the backend, because radios of different
 * vendors are configured with different data (for example a register list
 * exported from a vendor tool). The backend's header provides the macro
 * that defines PHY objects, the macro that converts one to a
 * const struct basic_radio_phy pointer, and the backend's catalog of
 * certified PHYs. The binding of the radio's compatible names that header.
 *
 * This type is never defined: code that only selects a PHY holds a pointer
 * to it and does not need the backend type. A PHY object must be passed
 * only to a radio of the backend that defined it.
 *
 * Custom PHYs: an application may define several PHY objects, custom or
 * certified, and switches between them by passing another pointer in
 * basic_radio_config::phy while the radio is idle. The driver keeps no
 * table of PHYs; an application that selects PHYs by index keeps its own
 * array of const struct basic_radio_phy pointers.
 */
struct basic_radio_phy;

/**
 * @brief Standard PHY profiles.
 *
 * Vendor-neutral PHYs that radios of different vendors implement
 * bit-exactly, so that they interoperate. basic_radio_phy_get_std()
 * returns the backend's PHY object for a profile.
 *
 * A profile defines the waveform and the frame format, not the band: the
 * carrier frequency is a runtime parameter (basic_radio_config::frequency_hz)
 * within the range of the radio, see basic_radio_caps. A backend provides
 * the profiles its radio can transmit, in any of its bands, and returns
 * -ENOTSUP for the others. Each profile names the bands it is meant for;
 * the bit rate of a profile must suit the channel bandwidth the band
 * allows. Regulatory limits (duty cycle, TX power, channel plan) remain
 * the application's.
 *
 * All profiles share:
 *
 * - Modulation: 2-GFSK, BT = 0.5, with the deviation of the profile.
 * - Preamble: 32 bits of alternating ones and zeros, starting with one.
 * - Sync word: 32 bits, basic_radio_config::sync_word bits 31 to 0.
 * - Length field: one byte, the number of payload bytes, excluding the CRC.
 * - CRC: CRC-16 with polynomial 0x1021, initial value 0xFFFF, not
 *   reflected and without final XOR, over the length byte and the payload.
 * - No whitening. Every field is sent most significant bit first.
 */
enum basic_radio_std_phy {
	/** 1 Mbps, 250 kHz deviation (modulation index 0.5). For the 2.4 GHz band. */
	BASIC_RADIO_STD_PHY_2GFSK_1M = 0,
	/**
	 * 50 kbps, 25 kHz deviation (modulation index 1.0). For the sub-GHz
	 * bands (for example 433, 868 and 915 MHz).
	 */
	BASIC_RADIO_STD_PHY_2GFSK_50K = 1,
	/** Number of standard PHY profiles, not a profile. */
	BASIC_RADIO_STD_PHY_COUNT,
};

/**
 * @name Runtime configuration flags
 *
 * Fields of struct basic_radio_config applied by basic_radio_config().
 * Unknown bits cause basic_radio_config() to return -ENOTSUP.
 * @{
 */
/** Apply basic_radio_config::frequency_hz. */
#define BASIC_RADIO_CFG_FREQUENCY      BIT(0)
/** Apply basic_radio_config::sync_word. */
#define BASIC_RADIO_CFG_SYNC_WORD      BIT(1)
/** Apply basic_radio_config::tx_power_dbm. */
#define BASIC_RADIO_CFG_TX_POWER       BIT(2)
/** Apply basic_radio_config::max_packet_len. */
#define BASIC_RADIO_CFG_MAX_PACKET_LEN BIT(3)
/** @} */

/**
 * @brief Runtime radio configuration.
 *
 * phy selects the PHY object whose waveform is used. The backend switches
 * to it, reconfiguring the radio if needed. NULL keeps the active PHY; at
 * boot the active PHY is the backend's default PHY, if it has one, with its
 * default runtime parameters, so a radio with a default PHY is usable
 * without calling basic_radio_config().
 *
 * frequency_hz, sync_word, tx_power_dbm and max_packet_len are the common
 * runtime parameters and every backend applies them on top of the PHY. A
 * field is applied only when its BASIC_RADIO_CFG_* bit is set in flags.
 * A field whose bit is clear keeps its current value, except
 * frequency_hz, sync_word and tx_power_dbm when phy selects a PHY other
 * than the active one: those take the new PHY's defaults. max_packet_len
 * is kept across PHY changes and reduced to the largest length the new
 * PHY's length field can carry.
 */
struct basic_radio_config {
	/** PHY object, or NULL to keep the active PHY. */
	const struct basic_radio_phy *phy;
	/** Bitmask of BASIC_RADIO_CFG_* selecting the fields to apply. */
	uint32_t flags;
	/** Carrier frequency in Hz. */
	uint64_t frequency_hz;
	/** Sync word, LSB-aligned. Its length is defined by the PHY. */
	uint64_t sync_word;
	/** Maximum payload length in bytes, for sent and received packets. */
	uint16_t max_packet_len;
	/** TX power in dBm. */
	int8_t tx_power_dbm;
};

/** RSSI value of a packet whose signal strength is unknown. */
#define BASIC_RADIO_RSSI_INVALID INT8_MIN

/** @brief Per-packet RX metadata. */
struct basic_radio_rx_info {
	/** Received signal strength in dBm, or BASIC_RADIO_RSSI_INVALID if unknown. */
	int8_t rssi;
};

/**
 * @brief Event reported to basic_radio_callback_t.
 *
 * BASIC_RADIO_EVT_RX_PKT is reported only for packets that passed the
 * CRC check of the PHY, if the PHY has one.
 */
struct basic_radio_evt {
	/** Event type. */
	enum basic_radio_evt_type type;
	/** 0 on success, negative errno on error. Set for the final event of an operation. */
	int status;
	/**
	 * Time on the radio time base, in microseconds, at which the last bit
	 * of the sync word was received (BASIC_RADIO_EVT_RX_PKT) or sent
	 * (BASIC_RADIO_EVT_TX_DONE). 0 if unknown.
	 */
	uint64_t timestamp_us;
	/** Received payload, set for BASIC_RADIO_EVT_RX_PKT. */
	const uint8_t *data;
	/** Payload length in bytes, set for BASIC_RADIO_EVT_RX_PKT. */
	uint16_t len;
	/** RX metadata, set for BASIC_RADIO_EVT_RX_PKT. */
	struct basic_radio_rx_info info;
};

/**
 * @brief Event callback.
 *
 * The callback may run in interrupt context, often at a high priority. It
 * must not block, and it should return quickly: copy what is needed (for
 * example into a k_msgq) and process it in a thread. Logging, printing or
 * parsing packets in the callback delays other interrupts and threads.
 *
 * @p evt and the payload it points to are valid only until the callback
 * returns; copy what is needed later. A backend may hold its RX buffer until
 * the callback returns. If packets arrive faster than the callback handles
 * them, the backend can run out of buffers and end the reception with
 * BASIC_RADIO_EVT_RX_DONE and status -ENOBUFS.
 *
 * The final event of an operation (TX_DONE, RX_DONE, TONE_DONE) is reported
 * after the radio is idle, so the callback can start the next operation.
 *
 * @param dev       Radio device.
 * @param evt       Event.
 * @param user_data Pointer given when the operation was started.
 */
typedef void (*basic_radio_callback_t)(const struct device *dev, const struct basic_radio_evt *evt,
				       void *user_data);

/**
 * @name TX flags
 *
 * Absolute times are in microseconds on the radio time base, see
 * basic_radio_time_get().
 *
 * Per-packet overrides in basic_radio_tx_params::flags. A field without its
 * flag uses the value set by basic_radio_config(). Unknown bits cause
 * basic_radio_send_async() to return -ENOTSUP.
 * @{
 */
/** Start TX at abs_start_time_us instead of immediately. */
#define BASIC_RADIO_TX_FLAG_SCHED_ABS BIT(0)
/** Use frequency_hz. */
#define BASIC_RADIO_TX_FLAG_FREQUENCY BIT(1)
/** Use tx_power_dbm. */
#define BASIC_RADIO_TX_FLAG_POWER     BIT(2)
/** Use sync_word. */
#define BASIC_RADIO_TX_FLAG_SYNC_WORD BIT(3)
/** @} */

/** @brief Per-packet parameters of basic_radio_send_async(). */
struct basic_radio_tx_params {
	/** Bitmask of BASIC_RADIO_TX_FLAG_*. */
	uint32_t flags;
	/** Absolute start time in microseconds, with BASIC_RADIO_TX_FLAG_SCHED_ABS. */
	uint64_t abs_start_time_us;
	/** Carrier frequency in Hz, with BASIC_RADIO_TX_FLAG_FREQUENCY. */
	uint64_t frequency_hz;
	/** Sync word, with BASIC_RADIO_TX_FLAG_SYNC_WORD. */
	uint64_t sync_word;
	/** TX power in dBm, with BASIC_RADIO_TX_FLAG_POWER. */
	int8_t tx_power_dbm;
};

/**
 * @name RX flags
 *
 * Per-operation options in basic_radio_rx_params::flags. A field without its
 * flag uses the value set by basic_radio_config(). Unknown bits cause
 * basic_radio_recv_async() to return -ENOTSUP.
 * @{
 */
/** Start RX at abs_start_time_us instead of immediately. */
#define BASIC_RADIO_RX_FLAG_SCHED_ABS    BIT(0)
/** Stop after the first packet instead of receiving continuously. */
#define BASIC_RADIO_RX_FLAG_ONE_SHOT     BIT(1)
/** Report packets without their payload (packet error rate tests). */
#define BASIC_RADIO_RX_FLAG_DISCARD_PAYL BIT(2)
/** Use frequency_hz. */
#define BASIC_RADIO_RX_FLAG_FREQUENCY    BIT(3)
/** Use sync_word. */
#define BASIC_RADIO_RX_FLAG_SYNC_WORD    BIT(4)
/** Use max_packet_len. */
#define BASIC_RADIO_RX_FLAG_MAX_LEN      BIT(5)
/** @} */

/** @brief Per-operation parameters of basic_radio_recv_async(). */
struct basic_radio_rx_params {
	/** Bitmask of BASIC_RADIO_RX_FLAG_*. */
	uint32_t flags;
	/** Absolute start time in microseconds, with BASIC_RADIO_RX_FLAG_SCHED_ABS. */
	uint64_t abs_start_time_us;
	/** Carrier frequency in Hz, with BASIC_RADIO_RX_FLAG_FREQUENCY. */
	uint64_t frequency_hz;
	/** Sync word, with BASIC_RADIO_RX_FLAG_SYNC_WORD. */
	uint64_t sync_word;
	/** Maximum payload length in bytes, with BASIC_RADIO_RX_FLAG_MAX_LEN. */
	uint16_t max_packet_len;
};

/**
 * @name Tone flags
 *
 * Options in basic_radio_tone_params::flags. A field without its flag uses
 * the value set by basic_radio_config(). Unknown bits cause
 * basic_radio_tone_async() to return -ENOTSUP.
 * @{
 */
/** Start the tone at abs_start_time_us instead of immediately. */
#define BASIC_RADIO_TONE_FLAG_SCHED_ABS BIT(0)
/** Use frequency_hz. */
#define BASIC_RADIO_TONE_FLAG_FREQUENCY BIT(1)
/** Use tx_power_dbm. */
#define BASIC_RADIO_TONE_FLAG_POWER     BIT(2)
/** @} */

/** @brief Parameters of basic_radio_tone_async(). */
struct basic_radio_tone_params {
	/** Bitmask of BASIC_RADIO_TONE_FLAG_*. */
	uint32_t flags;
	/** Absolute start time in microseconds, with BASIC_RADIO_TONE_FLAG_SCHED_ABS. */
	uint64_t abs_start_time_us;
	/** Carrier frequency in Hz, with BASIC_RADIO_TONE_FLAG_FREQUENCY. */
	uint64_t frequency_hz;
	/**
	 * Duration in microseconds, 0 to run until basic_radio_stop(). A
	 * duration longer than the backend supports returns -EINVAL.
	 */
	uint64_t duration_us;
	/** TX power in dBm, with BASIC_RADIO_TONE_FLAG_POWER. */
	int8_t tx_power_dbm;
};

/** @brief Radio capabilities returned by basic_radio_get_caps(). */
struct basic_radio_caps {
	/** Bitmask of enum basic_radio_capability. */
	uint32_t flags;
	/** Minimum carrier frequency of the active PHY in Hz. */
	uint64_t freq_min;
	/** Maximum carrier frequency of the active PHY in Hz. */
	uint64_t freq_max;
	/** Frequency step in millihertz. */
	uint32_t freq_resolution_millihz;
	/** Worst-case time to retune between frequencies in microseconds. */
	uint32_t retune_time_us;
	/** Latest start time of a scheduled operation, in microseconds from now. */
	uint32_t sched_horizon_us;
	/** Minimum TX power of the active PHY in dBm. */
	int8_t tx_power_min_dbm;
	/** Maximum TX power of the active PHY in dBm. */
	int8_t tx_power_max_dbm;
};

/**
 * @cond INTERNAL_HIDDEN
 *
 * Driver API, implemented by each backend and called by the wrappers below.
 */
__subsystem struct basic_radio_driver_api {
	int (*config)(const struct device *dev, const struct basic_radio_config *cfg);
	int (*send_async)(const struct device *dev, const uint8_t *data, uint16_t len,
			  const struct basic_radio_tx_params *params, basic_radio_callback_t cb,
			  void *user_data);
	int (*recv_async)(const struct device *dev, const struct basic_radio_rx_params *params,
			  basic_radio_callback_t cb, void *user_data);
	/* Optional */
	int (*tone_async)(const struct device *dev, const struct basic_radio_tone_params *params,
			  basic_radio_callback_t cb, void *user_data);
	int (*stop)(const struct device *dev, enum basic_radio_stop_mode mode);
	uint64_t (*time_get)(const struct device *dev);
	int (*get_caps)(const struct device *dev, struct basic_radio_caps *caps);
	int (*phy_get_std)(const struct device *dev, enum basic_radio_std_phy id,
			   const struct basic_radio_phy **phy);
	/* Vendor-specific */
	int (*ext_ctl)(const struct device *dev, uint32_t cmd, void *arg, size_t arg_sz);
};
/** @endcond */

/**
 * @brief Apply a runtime radio configuration.
 *
 * Switches to the PHY object in @p cfg->phy, if not NULL, and applies the
 * runtime parameters selected by @p cfg->flags on top of it. Changing to a
 * PHY with another radio configuration may reinitialize the radio. The
 * radio must be idle.
 *
 * @param dev Radio device.
 * @param cfg Configuration to apply.
 *
 * @retval 0 Success.
 * @retval -EBUSY Radio is not idle.
 * @retval -EINVAL A parameter is out of range for the selected PHY.
 * @retval -ENODEV @p cfg->phy is NULL and no PHY is active.
 * @retval -ENOTSUP The backend cannot drive the PHY in @p cfg->phy.
 * @retval -ENOTSUP @p cfg->flags has an unknown bit set.
 * @retval -EIO Radio reconfiguration failed.
 */
static inline int basic_radio_config(const struct device *dev, const struct basic_radio_config *cfg)
{
	const struct basic_radio_driver_api *api = dev->api;

	return api->config(dev, cfg);
}

/**
 * @brief Transmit a packet asynchronously.
 *
 * @p cb is called with BASIC_RADIO_EVT_TX_DONE when the frame has been sent
 * or the operation failed. @p data is copied before the function returns.
 *
 * @param dev       Radio device.
 * @param data      Payload to transmit.
 * @param len       Length of @p data in bytes.
 * @param params    Per-packet parameters, or NULL.
 * @param cb        Event callback.
 * @param user_data Pointer passed to @p cb.
 *
 * @retval 0 Operation started.
 * @retval -EBUSY Radio is not idle.
 * @retval -EINVAL @p len exceeds the configured maximum payload length.
 * @retval -EINVAL A parameter is out of range for the active PHY.
 * @retval -ENODEV No PHY is active.
 * @retval -ENOTSUP @p params has an unsupported flag set.
 * @retval -ETIME The scheduled start time has passed.
 * @retval -EIO The radio rejected the operation.
 */
static inline int basic_radio_send_async(const struct device *dev, const uint8_t *data,
					 uint16_t len, const struct basic_radio_tx_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	const struct basic_radio_driver_api *api = dev->api;

	return api->send_async(dev, data, len, params, cb, user_data);
}

/**
 * @brief Start receiving asynchronously.
 *
 * @p cb is called with BASIC_RADIO_EVT_RX_PKT for each received packet and
 * with BASIC_RADIO_EVT_RX_DONE when reception stops. The status of
 * BASIC_RADIO_EVT_RX_DONE is:
 * - 0: reception ended normally (for example a one-shot reception).
 * - -ECANCELED: reception was stopped with basic_radio_stop().
 * - -ETIME: the scheduled start time was missed.
 * - -ENOBUFS: the backend ran out of RX buffer space because packets came
 *   in faster than they were handled; keep the callback short (see
 *   basic_radio_callback_t) and start reception again.
 * - -EIO: other radio error.
 *
 * @param dev       Radio device.
 * @param params    Per-operation parameters, or NULL.
 * @param cb        Event callback.
 * @param user_data Pointer passed to @p cb.
 *
 * @retval 0 Reception started.
 * @retval -EBUSY Radio is not idle.
 * @retval -EINVAL A parameter is out of range for the active PHY.
 * @retval -ENODEV No PHY is active.
 * @retval -ENOTSUP @p params has an unsupported flag set.
 * @retval -ETIME The scheduled start time has passed.
 * @retval -EIO The radio rejected the operation.
 */
static inline int basic_radio_recv_async(const struct device *dev,
					 const struct basic_radio_rx_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	const struct basic_radio_driver_api *api = dev->api;

	return api->recv_async(dev, params, cb, user_data);
}

/**
 * @brief Start a continuous wave (tone) asynchronously.
 *
 * @p cb is called with BASIC_RADIO_EVT_TONE_DONE when the tone ends, after
 * its duration or on basic_radio_stop().
 *
 * @param dev       Radio device.
 * @param params    Tone parameters.
 * @param cb        Event callback.
 * @param user_data Pointer passed to @p cb.
 *
 * @retval 0 Tone started.
 * @retval -EBUSY Radio is not idle.
 * @retval -EINVAL A parameter is out of range for the active PHY.
 * @retval -ENODEV No PHY is active.
 * @retval -ENOSYS Backend does not support tones.
 * @retval -ENOTSUP @p params has an unsupported flag set.
 * @retval -ETIME The scheduled start time has passed.
 * @retval -EIO The radio rejected the operation.
 */
static inline int basic_radio_tone_async(const struct device *dev,
					 const struct basic_radio_tone_params *params,
					 basic_radio_callback_t cb, void *user_data)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->tone_async == NULL) {
		return -ENOSYS;
	}

	return api->tone_async(dev, params, cb, user_data);
}

/**
 * @brief Stop the active operation.
 *
 * The final event of the operation follows through its callback.
 *
 * @param dev  Radio device.
 * @param mode Stop mode.
 *
 * @retval 0 Stop initiated.
 * @retval -EALREADY No operation in progress.
 * @retval -EBUSY @p mode is BASIC_RADIO_STOP_DESCHEDULE and the operation already started.
 * @retval -EINVAL @p mode is not a valid stop mode.
 * @retval -ENOSYS Backend does not support stop.
 */
static inline int basic_radio_stop(const struct device *dev, enum basic_radio_stop_mode mode)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->stop == NULL) {
		return -ENOSYS;
	}

	return api->stop(dev, mode);
}

/**
 * @brief Get the current radio time.
 *
 * The radio time base is a 64-bit microsecond counter that starts at init
 * and does not wrap in practice. Scheduled start times and event
 * timestamps use it. Every backend that reports BASIC_RADIO_CAP_SCHED
 * implements it.
 *
 * @param dev Radio device.
 *
 * @return Current time in microseconds on the radio time base, 0 if the
 *         backend has no time base.
 */
static inline uint64_t basic_radio_time_get(const struct device *dev)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->time_get == NULL) {
		return 0U;
	}

	return api->time_get(dev);
}

/**
 * @brief Get the PHY object of a standard PHY profile.
 *
 * Pass the result in basic_radio_config::phy to select the profile.
 *
 * @param dev Radio device.
 * @param id  Standard PHY profile.
 * @param phy Set to the backend's PHY object for @p id.
 *
 * @retval 0 Success.
 * @retval -EINVAL @p id is not a standard PHY profile.
 * @retval -ENOSYS Backend does not implement standard PHY profiles.
 * @retval -ENOTSUP Backend has no PHY for @p id.
 */
static inline int basic_radio_phy_get_std(const struct device *dev, enum basic_radio_std_phy id,
					  const struct basic_radio_phy **phy)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->phy_get_std == NULL) {
		return -ENOSYS;
	}

	return api->phy_get_std(dev, id, phy);
}

/**
 * @brief Get the radio capabilities with the active PHY.
 *
 * @param dev  Radio device.
 * @param caps Filled with the capabilities.
 *
 * @retval 0 Success.
 * @retval -ENODEV No PHY is active.
 * @retval -ENOSYS Backend does not implement get_caps.
 */
static inline int basic_radio_get_caps(const struct device *dev, struct basic_radio_caps *caps)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->get_caps == NULL) {
		return -ENOSYS;
	}

	return api->get_caps(dev, caps);
}

/**
 * @brief Run a vendor-specific command.
 *
 * Commands and their arguments are defined by the backend's header.
 *
 * @param dev    Radio device.
 * @param cmd    Vendor command.
 * @param arg    Command argument.
 * @param arg_sz Size of @p arg in bytes.
 *
 * @retval 0 Command handled.
 * @retval -EINVAL @p arg or @p arg_sz does not match @p cmd.
 * @retval -ENOSYS Backend does not implement vendor commands.
 * @retval -ENOTSUP Backend does not recognize @p cmd.
 */
static inline int basic_radio_ext_ctl(const struct device *dev, uint32_t cmd, void *arg,
				      size_t arg_sz)
{
	const struct basic_radio_driver_api *api = dev->api;

	if (api->ext_ctl == NULL) {
		return -ENOSYS;
	}

	return api->ext_ctl(dev, cmd, arg, arg_sz);
}

#ifdef __cplusplus
}
#endif

/**
 * @}
 */

#endif /* ZEPHYR_INCLUDE_DRIVERS_BASIC_RADIO_H_ */
