/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Public API of the TI CC14xx transceiver driver
 * @ingroup ti_cc14xx_interface
 */

#ifndef ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_
#define ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>
#include <zephyr/sys/util_macro.h>
#include <zephyr/drivers/misc/ti_cc14xx/ti_cc14xx_protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup ti_cc14xx_interface TI CC14xx transceiver
 * @ingroup misc_interfaces
 *
 * Host side of the TI CC14xx transceiver (TRX) SPI protocol.
 *
 * The GPIOs and the SPI work queue are set up at boot. ti_cc14xx_open() resets
 * the TRX and reads the configurations stored on it, so the application
 * decides when the TRX starts. The other calls queue requests and return.
 * The TRX answers asynchronously: the result of a request goes to the callback
 * given with it, for the events it subscribed to.
 *
 * The calls may come from several threads; they run one at a time and each
 * waits at most CONFIG_TI_CC14XX_TIMEOUT_MS for buffers. Callbacks run on the
 * driver SPI work queue thread and must not block. A callback may queue a
 * request, which fails with -EBUSY while another call runs, but must not call
 * ti_cc14xx_open(), ti_cc14xx_close() or ti_cc14xx_wake(); signal a thread
 * instead.
 * @{
 */

/**
 * @name Events
 * @{
 */
/**
 * The link lost a block, a transport error record arrived, a last status
 * matched no request, or a time synchronization was not answered. Pending
 * requests fail and every call fails with -ENETDOWN until the application
 * closes and opens the device.
 */
#define TI_CC14XX_EVT_TRANSPORT_ERROR                BIT64(0)
/** A last status reported an error. */
#define TI_CC14XX_EVT_LAST_STATUS_ERROR              BIT64(1)
/** A command status arrived. */
#define TI_CC14XX_EVT_CMD_STATUS                     BIT64(2)
/** A command status arrived for the last command of a chain. */
#define TI_CC14XX_EVT_FINAL_CMD_STATUS               BIT64(3)
/** A command stop was answered. Always reported to the command callback. */
#define TI_CC14XX_EVT_STOP_STATUS                    BIT64(4)
/** A command store was answered. */
#define TI_CC14XX_EVT_CMD_STORE_COMPLETE             BIT64(5)
/** A command submit was answered. */
#define TI_CC14XX_EVT_CMD_SUBMIT_COMPLETE            BIT64(6)
/** Stream data arrived from the TRX. */
#define TI_CC14XX_EVT_STREAM_STORE_RECEIVED          BIT64(7)
/** The last fragment of a stream arrived from the TRX. */
#define TI_CC14XX_EVT_FINAL_STREAM_STORE_RECEIVED    BIT64(8)
/** Stream data arrived but did not fit the receive buffer. */
#define TI_CC14XX_EVT_STREAM_STORE_OVERFLOW          BIT64(9)
/** The TRX dropped received stream data (CRC failure), or freed TX space. */
#define TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED          BIT64(10)
/** The last fragment of a stream store was answered. */
#define TI_CC14XX_EVT_STREAM_STORE_COMPLETE          BIT64(11)
/** The last fragment of a configuration store was answered. */
#define TI_CC14XX_EVT_CONFIG_STORE_COMPLETE          BIT64(12)
/** A configuration persist was answered. */
#define TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE        BIT64(13)
/** A ping was answered. */
#define TI_CC14XX_EVT_PING_COMPLETE                  BIT64(14)
/** An RSSI request was answered. */
#define TI_CC14XX_EVT_GET_RSSI_COMPLETE              BIT64(15)
/** A version request was answered. */
#define TI_CC14XX_EVT_GET_VERSION_COMPLETE           BIT64(16)
/** A MAC address and UUID request was answered. */
#define TI_CC14XX_EVT_GET_MAC_UUID_COMPLETE          BIT64(18)
/** A device information request was answered. */
#define TI_CC14XX_EVT_GET_DEVICE_INFO_COMPLETE       BIT64(19)
/** A bootloader entry request was answered. */
#define TI_CC14XX_EVT_ENTER_SSBL_COMPLETE            BIT64(20)
/** A power mode request was answered. */
#define TI_CC14XX_EVT_POWER_MODE_COMPLETE            BIT64(21)
/** A get-time request was answered with the TRX time. */
#define TI_CC14XX_EVT_RECEIVED_TRX_TIME              BIT64(22)
/** Capture the host time now: the TRX time is sampled at this CS deassert. */
#define TI_CC14XX_EVT_CAPTURE_HOST_TIME              BIT64(23)
/** An NV allocate was answered. */
#define TI_CC14XX_EVT_NV_ALLOCATE_COMPLETE           BIT64(24)
/** An NV invalidate was answered. */
#define TI_CC14XX_EVT_NV_INVALIDATE_COMPLETE         BIT64(25)
/** An NV information request was answered. */
#define TI_CC14XX_EVT_NV_INFO_COMPLETE               BIT64(26)
/** An NV erase was answered. */
#define TI_CC14XX_EVT_NV_ERASE_COMPLETE              BIT64(27)
/** The TRX NV failed its consistency check and must be erased. */
#define TI_CC14XX_EVT_NV_CORRUPT                     BIT64(28)
/** An RF mode request was answered. */
#define TI_CC14XX_EVT_SET_RF_MODE_COMPLETE           BIT64(29)
/** A DIO setup was answered. */
#define TI_CC14XX_EVT_DIO_SETUP_COMPLETE             BIT64(30)
/** A device configuration store was answered. */
#define TI_CC14XX_EVT_DEVICE_CONFIG_STORE_COMPLETE   BIT64(31)
/** A device configuration persist was answered. */
#define TI_CC14XX_EVT_DEVICE_CONFIG_PERSIST_COMPLETE BIT64(32)
/** @} */

/** Number of command slots on the TRX. */
#define TI_CC14XX_MAX_COMMANDS 6U
/** Number of configuration IDs on the TRX. */
#define TI_CC14XX_MAX_CONFIGS  15U
/** Number of stream IDs on the TRX. */
#define TI_CC14XX_MAX_STREAMS  15U

/**
 * @brief Callback for events from the TRX.
 *
 * @param dev Transceiver device.
 * @param ctx Command store, stream buffer or configuration data the events
 *            belong to, or NULL.
 * @param req Record received from the TRX, or NULL for
 *            TI_CC14XX_EVT_CAPTURE_HOST_TIME and for requests failed with
 *            TI_CC14XX_EVT_LAST_STATUS_ERROR after a transport error.
 * @param events Events observed, TI_CC14XX_EVT_* bits.
 * @param user_data User data given to ti_cc14xx_open().
 */
typedef void (*ti_cc14xx_callback_t)(const struct device *dev, const void *ctx,
				     const struct ti_cc14xx_req *req, uint64_t events,
				     void *user_data);

/**
 * @brief Reset the TRX and start the host protocol.
 *
 * Pulses the reset line, waits for the TRX to boot and reads the list of
 * configurations stored on it.
 *
 * @param dev Transceiver device.
 * @param general_cb Callback for TI_CC14XX_EVT_TRANSPORT_ERROR and
 *                   TI_CC14XX_EVT_NV_CORRUPT.
 * @param user_data Passed to every callback.
 *
 * @retval 0 Success.
 * @retval -EINVAL general_cb is NULL.
 * @retval -EALREADY The device is already open.
 * @retval -ENOMEM No buffer for the request.
 * @retval -ETIMEDOUT The TRX did not answer.
 * @retval -EIO The TRX rejected the configuration list request.
 * @retval -EWOULDBLOCK Called from an ISR or a driver callback.
 */
int ti_cc14xx_open(const struct device *dev, ti_cc14xx_callback_t general_cb, void *user_data);

/**
 * @brief Stop the host protocol.
 *
 * Waits for running API calls and the SPI transfer in progress, then drops the
 * requests that were not sent and the ones not answered, without calling
 * their callbacks. Call from a thread, not from a callback.
 *
 * @param dev Transceiver device.
 *
 * @retval 0 Success.
 * @retval -EALREADY The device is not open.
 * @retval -EWOULDBLOCK Called from an ISR or from a driver callback.
 */
int ti_cc14xx_close(const struct device *dev);

/**
 * @brief Register a buffer for a stream received from the TRX.
 *
 * The stream callback also gets TI_CC14XX_EVT_LAST_STATUS_ERROR,
 * TI_CC14XX_EVT_STREAM_STORE_OVERFLOW and TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED.
 *
 * @param dev Transceiver device.
 * @param id Stream ID, below TI_CC14XX_MAX_STREAMS.
 * @param[out] buf Buffer for the received data.
 * @param len Size of buf.
 * @param cb Stream callback.
 * @param events Events to report to cb.
 *
 * @retval 0 Success.
 * @retval -EINVAL Invalid ID or buffer.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_register_rx_stream(const struct device *dev, uint8_t id, uint8_t *buf, uint16_t len,
				 ti_cc14xx_callback_t cb, uint64_t events);

/**
 * @brief Store a configuration on the TRX.
 *
 * The data is split over several configuration store requests. The data must
 * stay valid until TI_CC14XX_EVT_CONFIG_STORE_COMPLETE.
 *
 * @param dev Transceiver device.
 * @param id Configuration ID, below TI_CC14XX_MAX_CONFIGS.
 * @param data Configuration data, whole 32-bit words.
 * @param len Length of data in bytes.
 * @param reference Host reference identifying the content.
 * @param force Store even if the TRX holds the same ID and reference.
 * @param cb Configuration callback.
 * @param events Events to report to cb.
 *
 * @retval 0 Requests queued.
 * @retval -EINVAL Invalid ID, data or length.
 * @retval -EALREADY The TRX holds this ID and reference and force is false.
 * @retval -ENOMEM No room on the host or the TRX.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_store_config(const struct device *dev, uint8_t id, const uint8_t *data, uint16_t len,
			   uint32_t reference, bool force, ti_cc14xx_callback_t cb,
			   uint64_t events);

/**
 * @brief Store a TX stream on the TRX.
 *
 * With a streaming retention policy only the first fragments are sent; the
 * rest follows when the TRX asks for it. The data must stay valid until
 * TI_CC14XX_EVT_STREAM_STORE_COMPLETE.
 *
 * @param dev Transceiver device.
 * @param id Stream ID, below TI_CC14XX_MAX_STREAMS.
 * @param data Stream data.
 * @param len Length of data.
 * @param retention Retention policy on the TRX.
 * @param cb Stream callback.
 * @param events Events to report to cb.
 *
 * @retval 0 Requests queued.
 * @retval -EINVAL Invalid ID, data or length.
 * @retval -ENOMEM No room on the host or the TRX.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_store_stream(const struct device *dev, uint8_t id, const uint8_t *data, uint16_t len,
			   enum ti_cc14xx_stream_retention retention, ti_cc14xx_callback_t cb,
			   uint64_t events);

/**
 * @brief Continue a continuous stream.
 *
 * The stream must have been started with ti_cc14xx_store_stream() and
 * TI_CC14XX_RETENTION_FLUSH_STREAMING_CONTINUOUS, and its previous part must
 * be sent. On -ENOMEM or -EBUSY retry after TI_CC14XX_EVT_STREAM_FLUSH_RECEIVED.
 *
 * TI_CC14XX_EVT_STREAM_STORE_COMPLETE is reported for every part, when the TRX
 * has taken its last fragment: the data of that part is then free. The stream
 * itself is complete with the part sent with @p end_stream.
 *
 * @param dev Transceiver device.
 * @param id Stream ID used with ti_cc14xx_store_stream().
 * @param data Next part of the stream.
 * @param len Length of data.
 * @param end_stream This is the last part.
 *
 * @retval 0 Requests queued.
 * @retval -EINVAL Unknown or not continued stream, or invalid data.
 * @retval -ENOMEM No room on the host or the TRX.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY The previous part is not sent yet, another call did not
 *         finish in time, or a callback called while another call runs.
 */
int ti_cc14xx_continue_stream(const struct device *dev, uint8_t id, const uint8_t *data,
			      uint16_t len, bool end_stream);

/**
 * @brief Store radio commands on the TRX, and optionally submit one.
 *
 * A stored command stays in its slot until it is replaced or the TRX resets.
 * The command callback also gets TI_CC14XX_EVT_LAST_STATUS_ERROR. The command
 * stores must stay valid while the commands are in use: they are passed back as
 * the callback context.
 *
 * @param dev Transceiver device.
 * @param cmds Command stores.
 * @param num_cmds Number of entries in cmds, at most TI_CC14XX_MAX_COMMANDS.
 * @param cmd_to_submit Command to submit after storing, or NULL.
 * @param cb Command callback.
 * @param events Events to report to cb.
 *
 * @retval 0 Requests queued.
 * @retval -EINVAL Invalid slot, or no command in the slot to submit.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_store_cmds(const struct device *dev, const struct ti_cc14xx_req_cmd_store *cmds,
			 uint8_t num_cmds, const struct ti_cc14xx_req_cmd_store *cmd_to_submit,
			 ti_cc14xx_callback_t cb, uint64_t events);

/**
 * @brief Submit a stored command.
 *
 * @param dev Transceiver device.
 * @param slot Command slot.
 *
 * @retval 0 Request queued.
 * @retval -EINVAL No command stored in this slot.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_submit_cmd(const struct device *dev, uint8_t slot);

/**
 * @brief Stop a command.
 *
 * The command callback gets TI_CC14XX_EVT_STOP_STATUS with the answer.
 *
 * @param dev Transceiver device.
 * @param slot Command slot.
 * @param stop_type How to stop the command.
 *
 * @retval 0 Request queued.
 * @retval -EINVAL No command stored in this slot.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_stop_cmd(const struct device *dev, uint8_t slot, enum ti_cc14xx_stop_type stop_type);

/**
 * @brief Ping the TRX.
 *
 * @param dev Transceiver device.
 * @param ping_data Selects the TRX answer, see struct ti_cc14xx_req_ping.
 * @param cb Called with TI_CC14XX_EVT_PING_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_ping(const struct device *dev, uint8_t ping_data, ti_cc14xx_callback_t cb);

/**
 * @brief Persist a stored configuration to NV.
 *
 * The configuration callback gets TI_CC14XX_EVT_CONFIG_PERSIST_COMPLETE.
 *
 * @param dev Transceiver device.
 * @param id Configuration ID.
 *
 * @retval 0 Request queued.
 * @retval -EINVAL Unknown configuration.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_persist_config(const struct device *dev, uint8_t id);

/**
 * @brief Read the TRX time for time synchronization.
 *
 * cb gets TI_CC14XX_EVT_CAPTURE_HOST_TIME at the CS deassert where the TRX
 * samples its time, then TI_CC14XX_EVT_RECEIVED_TRX_TIME with that time.
 *
 * @param dev Transceiver device.
 * @param cb Time callback.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY A time synchronization is already running, another call did
 *         not finish in time, or a callback called while another call runs.
 */
int ti_cc14xx_start_time_sync(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Read the current RSSI.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_GET_RSSI_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_get_rssi(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Read the TRX firmware version.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_GET_VERSION_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_get_version(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Read the TRX MAC address and UUID.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_GET_MAC_UUID_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_get_mac_uuid(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Read the TRX device information.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_GET_DEVICE_INFO_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_get_device_info(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Make the TRX enter its secure bootloader at the next reset.
 *
 * Close the device and reset the TRX after TI_CC14XX_EVT_ENTER_SSBL_COMPLETE.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_ENTER_SSBL_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_enter_ssbl(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Change the TRX power mode.
 *
 * After a shutdown the TRX keeps only what is persisted in NV; wake it with
 * ti_cc14xx_wake() and store the rest again.
 *
 * @param dev Transceiver device.
 * @param mode Power mode.
 * @param cb Called with TI_CC14XX_EVT_POWER_MODE_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_set_power_mode(const struct device *dev, enum ti_cc14xx_power_mode mode,
			     ti_cc14xx_callback_t cb);

/**
 * @brief Wake the TRX and wait until it can take requests.
 *
 * @param dev Transceiver device.
 *
 * @retval 0 Success.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 * @retval -ETIMEDOUT The wake did not get onto the SPI bus in time. If it could
 *         not be withdrawn, the link is lost as well.
 * @retval -EIO The SPI transfer of the wake failed.
 * @retval -EWOULDBLOCK Called from an ISR or a driver callback.
 */
int ti_cc14xx_wake(const struct device *dev);

/**
 * @brief Erase the TRX NV.
 *
 * @param dev Transceiver device.
 * @param cb Called with TI_CC14XX_EVT_NV_ERASE_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_erase_nv(const struct device *dev, ti_cc14xx_callback_t cb);

/**
 * @brief Change the TRX RF mode.
 *
 * @param dev Transceiver device.
 * @param rf_mode RF mode.
 * @param cb Called with TI_CC14XX_EVT_SET_RF_MODE_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_set_rf_mode(const struct device *dev, enum ti_cc14xx_rf_mode rf_mode,
			  ti_cc14xx_callback_t cb);

/**
 * @brief Set up the TRX DIOs.
 *
 * Stop the commands first: the TRX rejects the request while one runs.
 *
 * @param dev Transceiver device.
 * @param dio_config DIO functions.
 * @param cb Called with TI_CC14XX_EVT_DIO_SETUP_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -EINVAL dio_config is NULL.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_dio_setup(const struct device *dev, const struct ti_cc14xx_dio_config *dio_config,
			ti_cc14xx_callback_t cb);

/**
 * @brief Store the TRX device configuration.
 *
 * Selects the clock and voltage sources, the initial DIO functions, the power
 * policy and the RF mode. The TRX boots on its RC oscillator and its radio
 * fails until a crystal or TCXO source is configured.
 *
 * @param dev Transceiver device.
 * @param device_config Device configuration.
 * @param cb Called with TI_CC14XX_EVT_DEVICE_CONFIG_STORE_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -EINVAL device_config is NULL.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_store_device_config(const struct device *dev,
				  const struct ti_cc14xx_device_config *device_config,
				  ti_cc14xx_callback_t cb);

/**
 * @brief Persist the stored device configuration to NV.
 *
 * @param dev Transceiver device.
 * @param allow_replace Replace a persisted device configuration.
 * @param cb Called with TI_CC14XX_EVT_DEVICE_CONFIG_PERSIST_COMPLETE.
 *
 * @retval 0 Request queued.
 * @retval -ENOMEM No room on the host.
 * @retval -ENODEV The device is not open.
 * @retval -ENETDOWN The link is lost; close and open the device.
 * @retval -EBUSY Another call did not finish in time, or a callback called
 *         while another call runs.
 */
int ti_cc14xx_persist_device_config(const struct device *dev, bool allow_replace,
				    ti_cc14xx_callback_t cb);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_H_ */
