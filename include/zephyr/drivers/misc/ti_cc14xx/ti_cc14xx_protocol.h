/*
 * Copyright (c) 2022-2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Wire protocol of the TI CC14xx transceiver SPI interface
 * @ingroup ti_cc14xx_protocol
 */

#ifndef ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_PROTOCOL_H_
#define ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_PROTOCOL_H_

#include <stdint.h>
#include <zephyr/toolchain.h>
#include <zephyr/sys/util_macro.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup ti_cc14xx_protocol TI CC14xx wire protocol
 * @ingroup ti_cc14xx_interface
 *
 * Records exchanged with the transceiver firmware. The layouts are fixed by the
 * firmware: field order, widths and enum values must not change. The records
 * are sent as they are laid out in memory, so the host must be little-endian
 * like the firmware.
 * @{
 */

/** Size of one SPI block: transaction header, payload and CRC. */
#define TI_CC14XX_SPI_BLOCK_SIZE 128U

/** Transaction header, the first four bytes of every SPI block. */
union ti_cc14xx_transaction_header {
	/** TRX to host direction. */
	struct {
		/** Free SPI blocks on the TRX; 15 means 15 or more. */
		uint32_t free: 4;
		uint32_t res0: 1;
		/** Error detected; poll until the error record has been read. */
		uint32_t error: 1;
		/** 1 when the transaction has no payload. */
		uint32_t data_rdy_n: 1;
		/** 1 when the TRX is not ready. */
		uint32_t chip_rdy_n: 1;
		uint32_t len: 8;
		uint32_t tid_tx: 4;
		uint32_t tid_ack: 4;
		uint32_t status: 8;
	} trx;
	/** Host to TRX direction. */
	struct {
		/** See @ref ti_cc14xx_strobe_cmd. */
		uint32_t strobe: 8;
		uint32_t len: 8;
		uint32_t tid_tx: 4;
		uint32_t tid_ack: 4;
		uint32_t strobe_param: 8;
	} host;
	uint32_t u32;
	uint8_t u8[4];
};

/** Strobe commands carried in the host transaction header. */
enum ti_cc14xx_strobe_cmd {
	TI_CC14XX_STROBE_NONE = 0,
	TI_CC14XX_STROBE_MAGIC = 0x7E,
	TI_CC14XX_STROBE_RESERVED = 0x7F,
};

/** Parameters of the MAGIC strobe command. */
enum ti_cc14xx_strobe_magic_param {
	TI_CC14XX_STROBE_MAGIC_SWD_IO_LRF = 0x1,
	TI_CC14XX_STROBE_MAGIC_SWD_IO_RESET = 0x2,
	TI_CC14XX_STROBE_MAGIC_DIO0_GPI = 0x3,
	TI_CC14XX_STROBE_MAGIC_DIO0_SFD = 0x4,
	TI_CC14XX_STROBE_MAGIC_DIO1_GPI = 0x5,
	TI_CC14XX_STROBE_MAGIC_DIO1_TRC = 0x6,
	TI_CC14XX_STROBE_MAGIC_CC1407_DIO0_GPI = 0x3,
	TI_CC14XX_STROBE_MAGIC_CC1407_DIO0_SFD = 0x4,
	TI_CC14XX_STROBE_MAGIC_CC1407_DIO4_GPI = 0x5,
	TI_CC14XX_STROBE_MAGIC_CC1407_DIO4_TRC = 0x6,
};

/** SPI block: header followed by the payload. */
struct ti_cc14xx_spi_block {
	union ti_cc14xx_transaction_header header;
	uint8_t payload[];
};

/** Request types. */
enum ti_cc14xx_req_type {
	TI_CC14XX_REQ_INVALID = 0,
	TI_CC14XX_REQ_LAST_STATUS = 1,
	TI_CC14XX_REQ_TRANSPORT_ERROR = 2,
	TI_CC14XX_REQ_CMD_STORE = 16,
	TI_CC14XX_REQ_CMD_SUBMIT = 17,
	TI_CC14XX_REQ_CMD_STOP = 18,
	TI_CC14XX_REQ_CMD_STATUS = 19,
	TI_CC14XX_REQ_STREAM_STORE = 32,
	TI_CC14XX_REQ_STREAM_FLUSH = 33,
	TI_CC14XX_REQ_CONFIG_STORE = 48,
	TI_CC14XX_REQ_CONFIG_PERSIST = 49,
	TI_CC14XX_REQ_CONFIG_LIST = 50,
	TI_CC14XX_REQ_CONFIG_LIST_RSP = 51,
	TI_CC14XX_REQ_CONFIG_FLUSH = 52,
	TI_CC14XX_REQ_DEVICE_CONFIG_STORE = 56,
	TI_CC14XX_REQ_DEVICE_CONFIG_PERSIST = 57,
	TI_CC14XX_REQ_DEVICE_CONFIG_GET = 58,
	TI_CC14XX_REQ_DEVICE_CONFIG_GET_RSP = 59,
	TI_CC14XX_REQ_UTIL_TIME = 64,
	TI_CC14XX_REQ_UTIL_RSSI = 65,
	TI_CC14XX_REQ_UTIL_INFO_VERSION = 66,
	TI_CC14XX_REQ_UTIL_STROBE = 67,
	TI_CC14XX_REQ_UTIL_INFO_MAC_UUID = 68,
	TI_CC14XX_REQ_UTIL_INFO_DEVICE = 69,
	/** Enter the secure bootloader at the next reset; the host resets the TRX. */
	TI_CC14XX_REQ_UTIL_ENTER_SSBL = 70,
	TI_CC14XX_REQ_UTIL_POWER_MODE = 71,
	TI_CC14XX_REQ_UTIL_RF_MODE = 72,
	TI_CC14XX_REQ_NV_ALLOCATE = 80,
	TI_CC14XX_REQ_NV_WRITE = 81,
	TI_CC14XX_REQ_NV_FINALIZE = 82,
	TI_CC14XX_REQ_NV_INVALIDATE = 83,
	TI_CC14XX_REQ_NV_GET = 84,
	TI_CC14XX_REQ_NV_INFO = 85,
	TI_CC14XX_REQ_NV_ERASE = 86,
	/** NV consistency check failed; NV must be erased. */
	TI_CC14XX_REQ_NV_CORRUPT = 87,
	TI_CC14XX_REQ_DIO_SETUP = 91,
	TI_CC14XX_REQ_PING = 127,
};

/** Header of every request record. */
struct ti_cc14xx_req_header {
	/** Record length in bytes, header included. */
	uint8_t len;
	/** See @ref ti_cc14xx_req_type. Bit 7 is reserved. */
	uint8_t request;
};

/** Generic request record. Records start 32-bit aligned in the payload. */
struct ti_cc14xx_req {
	struct ti_cc14xx_req_header header;
	uint8_t data[];
};

/** Transport error codes. */
enum ti_cc14xx_transport_error {
	TI_CC14XX_TRANSPORT_ERROR_CRC = 0,
	TI_CC14XX_TRANSPORT_ERROR_RX_ALLOC = 1,
	TI_CC14XX_TRANSPORT_ERROR_TX_ALLOC = 2,
	TI_CC14XX_TRANSPORT_ERROR_TID_UNEXPECTED = 3,
};

/** Transport error report from the TRX. */
struct ti_cc14xx_req_transport_error {
	struct ti_cc14xx_req_header header;
	uint8_t tid_ok: 4;
	uint8_t tid_error: 4;
	/** See @ref ti_cc14xx_transport_error. */
	uint8_t error;
};

/**
 * Ping request.
 *
 * With ping_data 0xAE the TRX also sends back a ping with the inverted data.
 * With 0xAB it answers NOT_IMPLEMENTED and keeps the request (test of a leak).
 */
struct ti_cc14xx_req_ping {
	struct ti_cc14xx_req_header header;
	uint8_t ping_data;
};

/** Firmware version, last status parameter of a version request. */
struct ti_cc14xx_last_status_version {
	uint8_t major;
	uint8_t minor;
	uint8_t patch;
	uint8_t build;
	uint32_t hash;
};

/** MAC address and UUID, last status parameter of a MAC/UUID request. */
struct ti_cc14xx_last_status_mac_uuid {
	uint8_t mac_address[8];
	/** Device-unique, not sequential across parts. */
	uint8_t uuid[8];
};

/** Device information, last status parameter of a device information request. */
struct ti_cc14xx_last_status_device {
	uint32_t device_id;
	uint32_t part_id;
};

/** Descriptor of a stored or persisted configuration. */
struct ti_cc14xx_stream_descriptor {
	uint16_t stream_id: 6;
	uint16_t persisted: 1;
	uint16_t reserved: 9;
	uint16_t length;
	/** Host reference given when the configuration was stored. */
	uint32_t reference;
};

/** NV usage, last status parameter of an NV information request. */
struct ti_cc14xx_last_status_nv_info {
	uint16_t capacity;
	uint16_t available;
	uint16_t utilized;
};

/** Parameters appended to a last status, by originating request. */
union ti_cc14xx_last_status_params {
	/** TRX time in microseconds at CS deassert of the get-time transaction. */
	uint32_t get_time_rsp;
	/** Command status after a stop, see @ref ti_cc14xx_cmd_status. */
	uint8_t stop_req_status;
	/** RSSI in dBm; 127 means no valid sample. */
	int8_t get_rssi_rsp;
	/** Command status after a submit, see @ref ti_cc14xx_cmd_status. */
	uint8_t submit_req_rsp;
	struct ti_cc14xx_last_status_version get_version_rsp;
	struct ti_cc14xx_last_status_mac_uuid get_mac_uuid_rsp;
	struct ti_cc14xx_last_status_device get_device_rsp;
	struct ti_cc14xx_last_status_nv_info nv_info;
	/** Number of stored configurations. */
	uint8_t config_list_rsp;
};

/** Answer of the TRX to every request or strobe it receives. */
struct ti_cc14xx_req_last_status {
	struct ti_cc14xx_req_header header;
	/** Originating request type. */
	uint8_t req: 7;
	/** 1 when the originating request was a strobe. */
	uint8_t strobe: 1;
	/** Transaction ID of the originating request. */
	uint8_t tid: 4;
	/** See @ref ti_cc14xx_req_status. */
	uint8_t status: 4;
	/** See @ref ti_cc14xx_last_status_params. */
	uint8_t params[];
};

/** Status codes of a last status. */
enum ti_cc14xx_req_status {
	TI_CC14XX_STATUS_SUCCESS = 0,
	TI_CC14XX_STATUS_FAILURE = 2,
	TI_CC14XX_STATUS_INVALID_PARAM = 3,
	TI_CC14XX_STATUS_INVALID_STATE = 4,
	TI_CC14XX_STATUS_INVALID_ALIGNMENT = 5,
	TI_CC14XX_STATUS_NOT_IMPLEMENTED = 15,
};

/** Radio command identifiers. */
enum ti_cc14xx_radio_cmd {
	TI_CC14XX_RADIO_CMD_NOOP = 0,
	TI_CC14XX_RADIO_CMD_TRANSMIT = 1,
	TI_CC14XX_RADIO_CMD_RECEIVE = 2,
	/** Not functional in the firmware. */
	TI_CC14XX_RADIO_CMD_CARRIER_SENSE = 3,
	TI_CC14XX_RADIO_CMD_TRANSMIT_TEST = 4,
	TI_CC14XX_RADIO_CMD_RECEIVE_TEST = 5,
};

/** RX search strategy, FSK PHYs only. */
enum ti_cc14xx_rx_search_strategy {
	TI_CC14XX_RX_SEARCH_SYNC = 0,
	TI_CC14XX_RX_SEARCH_ENERGY_SYNC = 1,
	/** A continuous preamble keeps RX running until the host stops it. */
	TI_CC14XX_RX_SEARCH_PREAMBLE_SYNC = 2,
	TI_CC14XX_RX_SEARCH_ENERGY_PREAMBLE_SYNC = 3,
};

/** Power amplifier selection. */
enum ti_cc14xx_tx_pa {
	/** 16 dBm PA. */
	TI_CC14XX_TX_PA_LOW = 0,
	/** 22 dBm PA, the only one supported with the OFDM modem. */
	TI_CC14XX_TX_PA_HIGH = 1,
};

/** Raw power setting of the 16 dBm PA. */
union ti_cc14xx_tx_power_table_value {
	struct {
		uint16_t ib: 6;
		uint16_t gain: 3;
		uint16_t gain2: 2;
		uint16_t boost: 2;
		uint16_t reserved: 3;
	};
	uint16_t raw_value;
};

/** Raw power setting of the 22 dBm PA. */
struct ti_cc14xx_tx_power_table_high_value {
	uint32_t fixgain: 8;
	uint32_t magnadj: 8;
	uint32_t pagain: 4;
	uint32_t daciref: 4;
	uint32_t dacitrim: 3;
	uint32_t filtattn: 3;
	uint32_t reserved: 2;
};

/**
 * TX power in 0.5 dB steps.
 *
 * The TRX uses the highest level of the PHY power table at or below the
 * requested level and fails the command if the level is outside the table.
 */
union ti_cc14xx_tx_power {
	struct {
		/** 1 adds 0.5 dB. */
		uint8_t fraction: 1;
		int8_t dbm: 7;
	};
	/** Twice the power in dBm. */
	int8_t raw_value;
};

/** TX power levels available in a PHY power table. */
struct ti_cc14xx_tx_power_levels {
	uint8_t num_entries;
	union ti_cc14xx_tx_power power_levels[];
};

/** Request the lowest TX power of the table. */
#define TI_CC14XX_TX_POWER_USE_MIN ((union ti_cc14xx_tx_power){.raw_value = -128})
/** Request the highest TX power of the table. */
#define TI_CC14XX_TX_POWER_USE_MAX ((union ti_cc14xx_tx_power){.raw_value = 125})
/** Use the raw power register value given in the command. */
#define TI_CC14XX_TX_POWER_USE_RAW ((union ti_cc14xx_tx_power){.raw_value = 126})

/** Modes of the TX test command. */
enum ti_cc14xx_tx_test_mode {
	TI_CC14XX_TX_TEST_UNMODULATED = 0,
	/** Unwhitened 8-bit pattern, FSK only. */
	TI_CC14XX_TX_TEST_MODULATED = 1,
	TI_CC14XX_TX_TEST_PN9 = 2,
	TI_CC14XX_TX_TEST_PACKET = 3,
};

/** Repeat count values of the TX test command. */
enum ti_cc14xx_tx_test_repeat {
	TI_CC14XX_TX_TEST_REPEAT_NONE = 0,
	TI_CC14XX_TX_TEST_REPEAT_INFINITE = 0xFFFF,
};

/** Raw PA setting of the TX test command, used with TI_CC14XX_TX_POWER_USE_RAW. */
union ti_cc14xx_tx_test_power_raw {
	struct {
		union ti_cc14xx_tx_power_table_value value;
		uint8_t temp_coeff;
	} low_pa;
	struct {
		struct ti_cc14xx_tx_power_table_high_value value;
	} high_pa;
};

/** Carrier sense modes. */
enum ti_cc14xx_cs_mode {
	TI_CC14XX_CS_MODE_ENERGY = 0,
	TI_CC14XX_CS_MODE_PREAMBLE = 1,
	TI_CC14XX_CS_MODE_AND = 2,
	TI_CC14XX_CS_MODE_OR = 3,
};

/** Carrier sense exit conditions. */
enum ti_cc14xx_cs_exit {
	TI_CC14XX_CS_EXIT_WAIT_FOR_IDLE = 0,
	TI_CC14XX_CS_EXIT_WAIT_FOR_BUSY = 1,
	TI_CC14XX_CS_EXIT_FAST = 2,
};

/** Invalid RSSI sample; as a carrier sense threshold, use the PHY setting. */
#define TI_CC14XX_RSSI_INVALID 127

/** Carrier sense threshold that keeps the PHY setting. */
#define TI_CC14XX_CS_RSSI_USE_PHY TI_CC14XX_RSSI_INVALID

/** PHY selection of a radio command. */
struct ti_cc14xx_phy {
	/** PHY feature bits. */
	uint16_t option_mask;
	/** 0: unused, 1-15: configuration stored with a config store. */
	uint8_t config_id: 4;
	uint8_t reserved: 4;
} __packed;

/** Frequency value that reuses the previous frequency. */
#define TI_CC14XX_FREQUENCY_REUSE_PREVIOUS 0

/** Transmit command parameters. */
struct ti_cc14xx_tx_params {
	struct ti_cc14xx_phy phy0;
	struct ti_cc14xx_phy phy1;
	struct ti_cc14xx_phy phy2;
	uint16_t stream_id;
	/**
	 * Frequency in kHz. A signed value within +/-2 MHz is a delta on the last
	 * calibrated frequency, applied without recalibration.
	 */
	uint32_t frequency: 24;
	uint32_t reserved: 4;
	/** See @ref ti_cc14xx_tx_pa. */
	uint32_t pa: 1;
	/** See @ref ti_cc14xx_modem. */
	uint32_t modem: 3;
	union ti_cc14xx_tx_power power;
} __packed;

/** Receive command parameters. */
struct ti_cc14xx_rx_params {
	struct ti_cc14xx_phy phy0;
	struct ti_cc14xx_phy phy1;
	struct ti_cc14xx_phy phy2;
	/** Stream ID of the stream stores the TRX sends on reception. */
	uint16_t stream_id;
	/** Frequency in kHz, see @ref ti_cc14xx_tx_params. */
	uint32_t frequency: 24;
	uint32_t reserved: 3;
	/** Switch PHY on a received Wi-SUN mode switch header. */
	uint32_t enable_mdr: 1;
	/** Send received fragments over SPI while the frame is still arriving. */
	uint32_t stream_early: 1;
	uint32_t modem: 3;
	/** Timeout in microseconds. */
	uint32_t timeout;
	/** See @ref ti_cc14xx_rx_search_strategy. */
	uint8_t search_strategy;
	/** Stay in RX after a packet until a stop command. */
	uint8_t repeat;
} __packed;

/** TX test command parameters. */
struct ti_cc14xx_tx_test_params {
	struct ti_cc14xx_phy phy0;
	struct ti_cc14xx_phy phy1;
	struct ti_cc14xx_phy phy2;
	uint16_t stream_id;
	/** Frequency in kHz, see @ref ti_cc14xx_tx_params. */
	uint32_t frequency: 24;
	/** See @ref ti_cc14xx_tx_test_mode. */
	uint32_t mode: 2;
	uint32_t reserved: 2;
	uint32_t pa: 1;
	uint32_t modem: 3;
	union ti_cc14xx_tx_power power;
	/** Modulated pattern (mode 1) or first header byte (mode 2). */
	uint8_t pattern;
	/** See @ref ti_cc14xx_tx_test_repeat; packet mode only. */
	uint16_t repeat;
	union ti_cc14xx_tx_test_power_raw power_raw;
} __packed;

/** RX test command parameters. */
struct ti_cc14xx_rx_test_params {
	struct ti_cc14xx_phy phy0;
	struct ti_cc14xx_phy phy1;
	struct ti_cc14xx_phy phy2;
	uint16_t stream_id;
	/** Frequency in kHz, see @ref ti_cc14xx_tx_params. */
	uint32_t frequency: 24;
	/** Never sync, stay in RX. */
	uint32_t test_nosync: 1;
	/** Drop received packets, for packet error rate tests. */
	uint32_t test_discard_packets: 1;
	uint32_t reserved: 1;
	uint32_t enable_mdr: 1;
	uint32_t stream_early: 1;
	uint32_t modem: 3;
	/** Sync search timeout in microseconds. */
	uint32_t timeout;
	uint8_t search_strategy;
	uint8_t repeat;
} __packed;

/** Carrier sense command parameters. */
struct ti_cc14xx_cs_params {
	struct ti_cc14xx_phy phy0;
	struct ti_cc14xx_phy phy1;
	struct ti_cc14xx_phy phy2;
	uint16_t rssi_window: 4;
	uint16_t rssi_count: 4;
	uint16_t corr_window: 4;
	uint16_t corr_count: 4;
	/** Frequency in kHz, see @ref ti_cc14xx_tx_params. */
	uint32_t frequency: 24;
	/** See @ref ti_cc14xx_cs_mode. */
	uint32_t mode: 2;
	/** See @ref ti_cc14xx_cs_exit. */
	uint32_t exit_condition: 2;
	uint32_t reserved0: 1;
	uint32_t modem: 3;
	/** Timeout in microseconds, 0 for none. */
	uint32_t timeout;
	/** RSSI threshold, or TI_CC14XX_CS_RSSI_USE_PHY. */
	int32_t rssi_override: 8;
	int32_t reserved1: 24;
} __packed;

/** Command specific parameters of a command store. */
union ti_cc14xx_radio_cmd_params {
	struct ti_cc14xx_tx_params tx;
	struct ti_cc14xx_rx_params rx;
	struct ti_cc14xx_tx_test_params tx_test;
	struct ti_cc14xx_rx_test_params rx_test;
	struct ti_cc14xx_cs_params cs;
};

/** Conflict policy of a command. */
enum ti_cc14xx_conflict_policy {
	TI_CC14XX_CONFLICT_ALWAYS_INTERRUPT = 0,
	/** Stop a running command without losing an active transfer. */
	TI_CC14XX_CONFLICT_POLITE = 1,
	TI_CC14XX_CONFLICT_NEVER_INTERRUPT = 2,
};

/** Modem selection. */
enum ti_cc14xx_modem {
	TI_CC14XX_MODEM_FSK = BIT(0),
	TI_CC14XX_MODEM_OOK = BIT(0),
	TI_CC14XX_MODEM_OFDM = BIT(1),
};

/** Store a radio command in one of the command slots. */
struct ti_cc14xx_req_cmd_store {
	struct ti_cc14xx_req_header header;
	/** Command slot, 0 to 5. */
	uint8_t slot;
	/** See @ref ti_cc14xx_radio_cmd. */
	uint8_t cmd_id;
	uint8_t reserved0;
	uint8_t slot_on_true: 7;
	uint8_t enable_on_true: 1;
	uint8_t slot_on_false: 7;
	uint8_t enable_on_false: 1;
	uint8_t slot_on_compare: 6;
	/** See @ref ti_cc14xx_status_match. */
	uint8_t enable_on_compare: 2;
	/** Status compared for the status-match branch. */
	int16_t next_status_compare;
	/** See @ref ti_cc14xx_trigger; used when first in a chain. */
	uint8_t trigger: 5;
	/** See @ref ti_cc14xx_conflict_policy. */
	uint8_t conflict_policy: 2;
	uint8_t allow_delay: 1;
	/** See @ref ti_cc14xx_trigger; used when not first in a chain. */
	uint8_t chain_trigger: 5;
	uint8_t chain_conflict_policy: 2;
	uint8_t chain_allow_delay: 1;
	/** See @ref ti_cc14xx_schedule_param. */
	uint32_t trigger_param;
	uint32_t chain_trig_param;
	union ti_cc14xx_radio_cmd_params params;
};

/** Status-match chaining options. */
enum ti_cc14xx_status_match {
	TI_CC14XX_STATUS_MATCH_IGNORE = 0,
	TI_CC14XX_STATUS_MATCH_STOP = 1,
	/** Branch to slot_on_compare on a match. */
	TI_CC14XX_STATUS_MATCH_BRANCH = 2,
};

/** Command triggers. */
enum ti_cc14xx_trigger {
	TI_CC14XX_TRIGGER_IMMEDIATE = 0,
	TI_CC14XX_TRIGGER_IO_EDGE = 2,
	/** Absolute time in microseconds. */
	TI_CC14XX_TRIGGER_TIME_ABSOLUTE = 3,
	/** TX only: start when the referenced stream has reached the TRX. */
	TI_CC14XX_TRIGGER_STREAM = 5,
	/** Previous start is sync found for RX and command start otherwise. */
	TI_CC14XX_TRIGGER_TIME_REL_PREV_START = 10,
	TI_CC14XX_TRIGGER_TIME_REL_PREV_END = 11,
};

/** Trigger parameter, by trigger type. */
union ti_cc14xx_schedule_param {
	struct {
		uint16_t io_num;
		uint16_t edge_polarity;
	} edge;
	uint32_t time_abs;
	uint32_t time_rel_prev_start;
	uint32_t time_rel_prev_end;
	uint32_t stream_id;
	uint32_t raw;
};

/** Submit a stored command. */
struct ti_cc14xx_req_cmd_submit {
	struct ti_cc14xx_req_header header;
	uint8_t slot;
};

/** Stop types. */
enum ti_cc14xx_stop_type {
	TI_CC14XX_STOP_NONE = 0,
	/** Stop only if the command has not started. */
	TI_CC14XX_STOP_DESCHEDULE_ONLY = 1,
	/** Finish the packet or transaction in progress first. */
	TI_CC14XX_STOP_GRACEFUL = 2,
	TI_CC14XX_STOP_HARD = 3,
};

/**
 * Stop a running or scheduled command.
 *
 * The last status carries the command status after the stop. A command status
 * record follows later unless the command was idle.
 */
struct ti_cc14xx_req_cmd_stop {
	struct ti_cc14xx_req_header header;
	uint8_t slot;
	/** See @ref ti_cc14xx_stop_type. */
	uint8_t stop_type;
};

/** Radio command status. */
enum ti_cc14xx_cmd_status {
	TI_CC14XX_CMD_STATUS_IDLE = 0x00,
	TI_CC14XX_CMD_STATUS_QUEUED = 0x01,
	TI_CC14XX_CMD_STATUS_SCHEDULED = 0x02,
	TI_CC14XX_CMD_STATUS_ACTIVE = 0x03,
	TI_CC14XX_CMD_STATUS_SUSPENDED = 0x04,
	TI_CC14XX_CMD_STATUS_DEFERRED = 0x05,
	TI_CC14XX_CMD_STATUS_FINISHED = 0x10,
	TI_CC14XX_CMD_STATUS_CHANNEL_IDLE = 0x11,
	TI_CC14XX_CMD_STATUS_CHANNEL_BUSY = 0x12,
	TI_CC14XX_CMD_STATUS_NO_SYNC = 0x14,
	TI_CC14XX_CMD_STATUS_RX_ERR = 0x15,
	TI_CC14XX_CMD_STATUS_REJECTED_START = 0x16,
	/** Mode switch packet received with mode switching disabled. */
	TI_CC14XX_CMD_STATUS_UNEXPECTED_MDR_RX = 0x17,
	TI_CC14XX_CMD_STATUS_DESCHEDULED_API = 0x31,
	TI_CC14XX_CMD_STATUS_DESCHEDULED_SCHEDULING = 0x32,
	TI_CC14XX_CMD_STATUS_GRACEFUL_STOP_TIMEOUT = 0x34,
	TI_CC14XX_CMD_STATUS_GRACEFUL_STOP_API = 0x35,
	TI_CC14XX_CMD_STATUS_GRACEFUL_STOP_SCHEDULING = 0x36,
	TI_CC14XX_CMD_STATUS_HARD_STOP_API = 0x39,
	TI_CC14XX_CMD_STATUS_HARD_STOP_SCHEDULING = 0x3A,
	TI_CC14XX_CMD_STATUS_ERROR = 0x80,
	TI_CC14XX_CMD_STATUS_ERROR_SETUP = 0x81,
	TI_CC14XX_CMD_STATUS_ERROR_PARAM = 0x82,
	TI_CC14XX_CMD_STATUS_ERROR_MISSING_TX_BUFFER = 0x83,
	TI_CC14XX_CMD_STATUS_ERROR_TX_BUFFER_CORRUPTION = 0x84,
	TI_CC14XX_CMD_STATUS_ERROR_RX_BUFFER_CORRUPTION = 0x85,
	TI_CC14XX_CMD_STATUS_ERROR_START_TOO_LATE = 0x86,
	TI_CC14XX_CMD_STATUS_ERROR_TX_FIFO = 0x87,
	TI_CC14XX_CMD_STATUS_ERROR_RX_FIFO = 0x88,
	/** Synthesizer error; also seen when no crystal source is configured. */
	TI_CC14XX_CMD_STATUS_ERROR_SYNTH = 0x89,
	/** Unknown command, probably the wrong firmware image. */
	TI_CC14XX_CMD_STATUS_ERROR_UNKNOWN_OP = 0x8A,
	TI_CC14XX_CMD_STATUS_ERROR_ALREADY_SUBMITTED = 0x8B,
};

/** Command status parameters of a receive command. */
struct ti_cc14xx_cmd_status_rx {
	uint16_t num_sync;
	/** Header checksums without error; follows num_sync without a checksum. */
	uint16_t num_header_ok;
	uint16_t num_crc_ok;
	/** RX data not yet sent over SPI. */
	uint8_t pending_rx;
	uint8_t reserved0;
};

/** Command status parameters of an RX test command. */
struct ti_cc14xx_cmd_status_rx_test {
	uint16_t num_sync;
	uint16_t num_header_ok;
	uint16_t num_crc_ok;
	uint8_t pending_rx;
	int8_t last_rssi;
	/** Modem specific. */
	uint16_t freq_offset;
	/** Modem specific. */
	uint16_t link_quality0;
	/** Modem specific. */
	uint16_t link_quality1;
};

/** Command status parameters of a TX test command. */
struct ti_cc14xx_cmd_status_tx_test {
	uint32_t num_sent;
};

/** Command status parameters, by command. */
union ti_cc14xx_cmd_status_params {
	struct ti_cc14xx_cmd_status_rx rx;
	struct ti_cc14xx_cmd_status_rx_test rx_test;
	struct ti_cc14xx_cmd_status_tx_test tx_test;
};

/** Chaining result of a command. */
enum ti_cc14xx_chain_action {
	TI_CC14XX_CHAIN_NONE = 0,
	TI_CC14XX_CHAIN_ON_TRUE = 1,
	TI_CC14XX_CHAIN_ON_FALSE = 2,
	TI_CC14XX_CHAIN_ON_MATCH = 3,
};

/** Command status sent by the TRX when a command ends. */
struct ti_cc14xx_req_cmd_status {
	struct ti_cc14xx_req_header header;
	/** See @ref ti_cc14xx_cmd_status. */
	uint8_t status;
	/** See @ref ti_cc14xx_radio_cmd. */
	uint8_t command_id;
	uint8_t slot;
	/** See @ref ti_cc14xx_chain_action. 0 means last command of the chain. */
	uint8_t chain_action;
	/** Slot branched to, valid when chain_action is not 0. */
	uint8_t chain_target;
	uint8_t reserved0;
	/** See @ref ti_cc14xx_cmd_status_params. */
	uint8_t params[];
};

/** Payload header modulation values. */
enum ti_cc14xx_modulation {
	TI_CC14XX_MODULATION_FSK = 0,
	TI_CC14XX_MODULATION_OFDM = 1,
};

/** SUN OFDM rates. */
enum ti_cc14xx_sun_ofdm_rate {
	TI_CC14XX_SUN_OFDM_MCS0 = 0,
	TI_CC14XX_SUN_OFDM_MCS1 = 1,
	TI_CC14XX_SUN_OFDM_MCS2 = 2,
	TI_CC14XX_SUN_OFDM_MCS3 = 3,
	TI_CC14XX_SUN_OFDM_MCS4 = 4,
	TI_CC14XX_SUN_OFDM_MCS5 = 5,
	TI_CC14XX_SUN_OFDM_MCS6 = 6,
};

/** Long range OFDM rates. */
enum ti_cc14xx_lr_ofdm_rate {
	TI_CC14XX_LR_OFDM_DSSS2 = 0,
	TI_CC14XX_LR_OFDM_DSSS4 = 1,
	TI_CC14XX_LR_OFDM_DSSS6 = 2,
	TI_CC14XX_LR_OFDM_DSSS8 = 3,
};

/** Payload header fields common to all PHYs except generic FSK. */
struct ti_cc14xx_payload_hdr_common {
	uint16_t length;
	uint16_t res0: 6;
	uint16_t modulation: 2;
	uint16_t res1: 8;
};

/** SUN OFDM payload header. */
struct ti_cc14xx_payload_hdr_sun_ofdm {
	/** Payload length, without packet metadata. */
	uint16_t length;
	/** See @ref ti_cc14xx_sun_ofdm_rate. */
	uint16_t rate: 4;
	uint16_t scrambler: 2;
	/** TI_CC14XX_MODULATION_OFDM. */
	uint16_t modulation: 2;
	/** RX started on an FSK PHY: ID of the PHY received on, nonzero if valid. */
	uint16_t new_phy_id: 8;
};

/** Long range OFDM payload header. */
struct ti_cc14xx_payload_hdr_ofdm_lr {
	uint8_t length;
	uint8_t reserved0;
	/** See @ref ti_cc14xx_lr_ofdm_rate. */
	uint8_t rate: 2;
	uint8_t reserved1: 4;
	uint8_t modulation: 2;
	uint8_t reserved3;
};

/**
 * SUN FSK payload header.
 *
 * In TX, mode_switch 1 ignores length and needs a valid new_phy_id. In RX,
 * mode_switch tells that the payload came on the alternate PHY.
 */
struct ti_cc14xx_payload_hdr_sun_fsk {
	uint16_t length;
	uint16_t whitening: 1;
	/** 0: CRC32, 1: CRC16. */
	uint16_t fcs_mode: 1;
	uint16_t mode_switch: 1;
	uint16_t res0: 3;
	/** TI_CC14XX_MODULATION_FSK. */
	uint16_t modulation: 2;
	uint16_t new_phy_id: 8;
};

/** Payload header, by PHY. */
union ti_cc14xx_payload_hdr {
	struct ti_cc14xx_payload_hdr_common common;
	struct ti_cc14xx_payload_hdr_sun_ofdm ofdm;
	struct ti_cc14xx_payload_hdr_ofdm_lr ofdmlr;
	struct ti_cc14xx_payload_hdr_sun_fsk sunfsk;
	uint16_t length;
	uint32_t u32;
	uint8_t u8[4];
};

/** Stream retention policies. */
enum ti_cc14xx_stream_retention {
	/** Flush when the command succeeds, keep for a retransmission otherwise. */
	TI_CC14XX_RETENTION_FLUSH_ON_SUCCESS = 0,
	/** Flush fragments once loaded into the radio. */
	TI_CC14XX_RETENTION_FLUSH_STREAMING = 1,
	TI_CC14XX_RETENTION_FLUSH_NEVER = 2,
	/** As FLUSH_STREAMING, and again after a pause to let the radio catch up. */
	TI_CC14XX_RETENTION_FLUSH_STREAMING_CONTINUOUS = 3,
};

/** Store a stream fragment. */
struct ti_cc14xx_req_stream_store {
	struct ti_cc14xx_req_header header;
	uint8_t stream_id: 6;
	uint8_t start: 1;
	/** More fragments follow. */
	uint8_t md: 1;
	/** See @ref ti_cc14xx_stream_retention. */
	uint8_t retention;
	uint8_t data[];
};

/**
 * Flush a stream.
 *
 * From the TRX: drops received data after a CRC failure, or asks for the rest
 * of a streamed TX stream.
 */
struct ti_cc14xx_req_stream_flush {
	struct ti_cc14xx_req_header header;
	uint8_t stream_id: 6;
	uint8_t reserved: 2;
};

/** Configuration ID of the front-end configuration (PA tables). */
#define TI_CC14XX_CONFIG_ID_FRONTEND 0

/** NV namespace of configurations, 0xcf0n for n in 0 to 15. */
#define TI_CC14XX_CONFIG_NV_NAMESPACE 0xcf00

/** Store a configuration fragment. */
struct ti_cc14xx_req_config_store {
	struct ti_cc14xx_req_header header;
	/**
	 * Configuration ID. The last status of a front-end (ID 0) store comes
	 * after the radio has run a setup command.
	 */
	uint8_t config_id: 6;
	uint8_t start: 1;
	uint8_t md: 1;
	uint8_t reserved;
	/** Host reference, reported back by a config list. */
	uint32_t reference;
	/** Whole 32-bit words. */
	uint8_t data[];
};

/** Flush a configuration. */
struct ti_cc14xx_req_config_flush {
	struct ti_cc14xx_req_header header;
	uint8_t config_id: 6;
	uint8_t reserved: 2;
};

/** Persist a configuration to NV. */
struct ti_cc14xx_req_config_persist {
	struct ti_cc14xx_req_header header;
	uint8_t config_id: 6;
	uint8_t reserved: 2;
};

/** List the stored configurations. */
struct ti_cc14xx_req_config_list {
	struct ti_cc14xx_req_header header;
};

/** Stored configurations, sent after the last status of a config list. */
struct ti_cc14xx_req_config_list_rsp {
	struct ti_cc14xx_req_header header;
	/** Index of the first descriptor, for pagination. */
	uint8_t start_at;
	uint8_t count;
	struct ti_cc14xx_stream_descriptor streams[];
};

/** Entry of the Wi-SUN mode switch table; applies to phy0. */
union ti_cc14xx_wisun_mdr_entry {
	struct {
		uint8_t mdr_byte;
		/** Ignore the mode bits 0-3 in the comparison (OFDM). */
		uint8_t ignore_mode: 1;
		/** Index into the channel plan IDs of the region, for the next frequency. */
		uint8_t channel_plan_id_idx: 3;
		uint8_t modem: 4;
		uint16_t option_mask;
	};
	uint32_t raw;
};

/** Mode switch table entry value meaning not found. */
#define TI_CC14XX_WISUN_MDR_ENTRY_NOT_FOUND ((union ti_cc14xx_wisun_mdr_entry){.raw = 0xFFFFFFFF})

/** Wi-SUN mode switch table; applies to phy0. */
struct ti_cc14xx_wisun_mdr_table {
	uint32_t num_entries;
	union ti_cc14xx_wisun_mdr_entry mapping_table[];
};

/** Wi-SUN mode switch delta frequencies. */
struct ti_cc14xx_wisun_mdr_delta_freq_table {
	/** Resolution of the entries in kHz. */
	uint8_t resolution;
	int8_t entry[];
};

/** Get the TRX time at CS deassert of the transaction carrying the request. */
struct ti_cc14xx_req_util_get_time {
	struct ti_cc14xx_req_header header;
};

/** Get the current RSSI during RX, for diagnostics. */
struct ti_cc14xx_req_util_get_rssi {
	struct ti_cc14xx_req_header header;
};

/** Get the firmware version. */
struct ti_cc14xx_req_util_get_version {
	struct ti_cc14xx_req_header header;
};

/** Strobe command sent as a request. */
struct ti_cc14xx_req_util_strobe {
	struct ti_cc14xx_req_header header;
	/** See @ref ti_cc14xx_strobe_cmd. */
	uint8_t strobe;
	/** See @ref ti_cc14xx_strobe_magic_param. */
	uint8_t param;
};

/** Get the MAC address and UUID. */
struct ti_cc14xx_req_util_get_mac_uuid {
	struct ti_cc14xx_req_header header;
};

/** Get the device information. */
struct ti_cc14xx_req_util_get_device {
	struct ti_cc14xx_req_header header;
};

/** Enter the secure bootloader at the next reset. */
struct ti_cc14xx_req_util_enter_ssbl {
	struct ti_cc14xx_req_header header;
};

/** Power modes. */
enum ti_cc14xx_power_mode {
	/** The TRX cold boots when CS is next asserted. */
	TI_CC14XX_POWER_MODE_SHUTDOWN = 0,
};

/**
 * Change the power mode.
 *
 * Fails with INVALID_STATE while a command runs or is scheduled.
 */
struct ti_cc14xx_req_util_power_mode {
	struct ti_cc14xx_req_header header;
	/** See @ref ti_cc14xx_power_mode. */
	uint8_t mode;
};

/** RF modes, each loads a different RF firmware. */
enum ti_cc14xx_rf_mode {
	/** SUN FSK, SUN OFDM, LR OFDM and SUN O-QPSK. */
	TI_CC14XX_RF_MODE_SUN = 0,
	TI_CC14XX_RF_MODE_PROP_FSK = 1,
	TI_CC14XX_RF_MODE_OOK = 2,
	TI_CC14XX_RF_MODE_XLR = 3,
	TI_CC14XX_RF_MODE_WMBUS = 4,
	TI_CC14XX_RF_MODE_PROP_FSK_PEAK_AGC = 6,
	TI_CC14XX_RF_MODE_SUN_PEAK_AGC = 7,
};

/** Change the RF mode. */
struct ti_cc14xx_req_util_rf_mode {
	struct ti_cc14xx_req_header header;
	/** See @ref ti_cc14xx_rf_mode. */
	uint8_t mode;
};

/** Module ID bits of an NV record ID. */
#define TI_CC14XX_NV_MODULE_NAMESPACE_MASK 0xff00

/** Allocate an NV record. */
struct ti_cc14xx_req_nv_allocate {
	struct ti_cc14xx_req_header header;
	uint16_t record_id;
	uint16_t length;
};

/** Write to an NV record. */
struct ti_cc14xx_req_nv_write {
	struct ti_cc14xx_req_header header;
	uint16_t record_id;
	uint16_t offset;
	uint16_t reserved;
	uint8_t data[];
};

/** Finalize an NV record. */
struct ti_cc14xx_req_nv_finalize {
	struct ti_cc14xx_req_header header;
	uint16_t record_id;
};

/** Invalidate an NV record. */
struct ti_cc14xx_req_nv_invalidate {
	struct ti_cc14xx_req_header header;
	uint16_t record_id;
};

/**
 * Get the NV records matching record_id under record_id_mask.
 *
 * Mask 0xFFFF matches one record, 0x0000 all of them.
 */
struct ti_cc14xx_req_nv_get {
	struct ti_cc14xx_req_header header;
	uint16_t record_id;
	uint16_t record_id_mask;
	uint16_t reserved;
};

/** Erase the whole NV. */
struct ti_cc14xx_req_nv_erase {
	struct ti_cc14xx_req_header header;
};

/** Get the NV usage. */
struct ti_cc14xx_req_nv_info {
	struct ti_cc14xx_req_header header;
};

/** NV corrupt notice from the TRX. */
struct ti_cc14xx_req_nv_corrupt {
	struct ti_cc14xx_req_header header;
};

/**
 * @name DIO functions
 *
 * Outputs unless stated otherwise. Preamble detect needs a carrier sense
 * command or a preamble search strategy, energy detect a carrier sense command
 * or an energy search strategy.
 * @{
 */

/** DIO0 functions. */
enum ti_cc14xx_dio0_config {
	TI_CC14XX_DIO0_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO0_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO0_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO0_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO0_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO0_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	/** High while the TRX is awake, low in standby. */
	TI_CC14XX_DIO0_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO0_HIGH_Z = 0x30,
	/** Input. */
	TI_CC14XX_DIO0_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO0_SFD = 0x41,
	TI_CC14XX_DIO0_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO0_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO0_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO0_LNA = 0x52,
	TI_CC14XX_DIO0_LOW_PA = 0x53,
	TI_CC14XX_DIO0_HIGH_PA = 0x54,
	TI_CC14XX_DIO0_RF_TRACE = 0x69,
	TI_CC14XX_DIO0_UNCHANGED = 0xFF,
};

/** DIO2 functions. */
enum ti_cc14xx_dio2_config {
	TI_CC14XX_DIO2_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO2_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO2_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO2_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO2_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO2_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO2_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO2_TCXO_EN = 0x23,
	TI_CC14XX_DIO2_HIGH_Z = 0x30,
	TI_CC14XX_DIO2_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO2_SFD = 0x41,
	TI_CC14XX_DIO2_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO2_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO2_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO2_LNA = 0x52,
	TI_CC14XX_DIO2_LOW_PA = 0x53,
	TI_CC14XX_DIO2_HIGH_PA = 0x54,
	TI_CC14XX_DIO2_RF_TRACE = 0x69,
	TI_CC14XX_DIO2_UNCHANGED = 0xFF,
};

/** DIO3 functions. */
enum ti_cc14xx_dio3_config {
	TI_CC14XX_DIO3_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO3_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO3_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO3_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO3_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO3_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO3_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO3_TCXO_EN = 0x23,
	TI_CC14XX_DIO3_HIGH_Z = 0x30,
	TI_CC14XX_DIO3_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO3_SFD = 0x41,
	TI_CC14XX_DIO3_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO3_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO3_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO3_LNA = 0x52,
	TI_CC14XX_DIO3_LOW_PA = 0x53,
	TI_CC14XX_DIO3_HIGH_PA = 0x54,
	TI_CC14XX_DIO3_RF_TRACE = 0x69,
	TI_CC14XX_DIO3_UNCHANGED = 0xFF,
};

/** DIO4 functions. */
enum ti_cc14xx_dio4_config {
	TI_CC14XX_DIO4_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO4_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO4_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO4_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO4_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO4_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO4_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO4_HIGH_Z = 0x30,
	TI_CC14XX_DIO4_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO4_SFD = 0x41,
	TI_CC14XX_DIO4_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO4_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO4_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO4_LNA = 0x52,
	TI_CC14XX_DIO4_LOW_PA = 0x53,
	TI_CC14XX_DIO4_HIGH_PA = 0x54,
	TI_CC14XX_DIO4_RF_TRACE = 0x69,
	TI_CC14XX_DIO4_UNCHANGED = 0xFF,
};

/** DIO5 functions. */
enum ti_cc14xx_dio5_config {
	TI_CC14XX_DIO5_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO5_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO5_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO5_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO5_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO5_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO5_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO5_HIGH_Z = 0x30,
	TI_CC14XX_DIO5_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO5_SFD = 0x41,
	TI_CC14XX_DIO5_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO5_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO5_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO5_LNA = 0x52,
	TI_CC14XX_DIO5_LOW_PA = 0x53,
	TI_CC14XX_DIO5_HIGH_PA = 0x54,
	TI_CC14XX_DIO5_RF_TRACE = 0x69,
	TI_CC14XX_DIO5_UNCHANGED = 0xFF,
};

/** DIO6 functions. */
enum ti_cc14xx_dio6_config {
	TI_CC14XX_DIO6_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO6_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO6_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO6_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO6_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO6_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO6_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO6_TCXO_EN = 0x23,
	TI_CC14XX_DIO6_HIGH_Z = 0x30,
	TI_CC14XX_DIO6_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO6_SFD = 0x41,
	TI_CC14XX_DIO6_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO6_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO6_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO6_LNA = 0x52,
	TI_CC14XX_DIO6_LOW_PA = 0x53,
	TI_CC14XX_DIO6_HIGH_PA = 0x54,
	TI_CC14XX_DIO6_RF_TRACE = 0x69,
	TI_CC14XX_DIO6_UNCHANGED = 0xFF,
};

/** DIO7 functions. */
enum ti_cc14xx_dio7_config {
	TI_CC14XX_DIO7_GPIO_SET_0 = 0x00,
	TI_CC14XX_DIO7_GPIO_SET_1 = 0x01,
	TI_CC14XX_DIO7_LOW_PA_AND_HIGH_PA = 0x11,
	TI_CC14XX_DIO7_LOW_PA_AND_LNA = 0x12,
	TI_CC14XX_DIO7_HIGH_PA_AND_LNA = 0x13,
	TI_CC14XX_DIO7_HIGH_PA_AND_LOW_PA_AND_LNA = 0x14,
	TI_CC14XX_DIO7_TRX_AWAKE = 0x18,
	TI_CC14XX_DIO7_TCXO_EN = 0x23,
	TI_CC14XX_DIO7_HIGH_Z = 0x30,
	TI_CC14XX_DIO7_INPUT_TRIGGER = 0x31,
	TI_CC14XX_DIO7_SFD = 0x41,
	TI_CC14XX_DIO7_ENERGY_DETECT = 0x42,
	TI_CC14XX_DIO7_PREAMBLE_DETECT = 0x43,
	TI_CC14XX_DIO7_ENERGY_DETECT_CH1 = 0x44,
	TI_CC14XX_DIO7_LNA = 0x52,
	TI_CC14XX_DIO7_LOW_PA = 0x53,
	TI_CC14XX_DIO7_HIGH_PA = 0x54,
	TI_CC14XX_DIO7_RF_TRACE = 0x69,
	TI_CC14XX_DIO7_UNCHANGED = 0xFF,
};

/** @} */

/**
 * DIO configuration.
 *
 * One byte per DIO on the wire: the firmware uses byte-sized enums, which are
 * wider with the Zephyr toolchains.
 */
struct ti_cc14xx_dio_config {
	/** See @ref ti_cc14xx_dio0_config. */
	uint8_t dio0;
	/** See @ref ti_cc14xx_dio2_config. */
	uint8_t dio2;
	/** See @ref ti_cc14xx_dio3_config. */
	uint8_t dio3;
	/** See @ref ti_cc14xx_dio4_config. */
	uint8_t dio4;
	/** See @ref ti_cc14xx_dio5_config. */
	uint8_t dio5;
	/** See @ref ti_cc14xx_dio6_config. */
	uint8_t dio6;
	/** See @ref ti_cc14xx_dio7_config. */
	uint8_t dio7;
};

/** NV namespace of the device configuration. */
#define TI_CC14XX_DEVICE_CONFIG_NV_NAMESPACE 0xdc00

/** Standby policies. */
enum ti_cc14xx_power_policy {
	TI_CC14XX_POWER_POLICY_STANDBY_DISALLOW = 0,
	TI_CC14XX_POWER_POLICY_STANDBY_ALLOW = 1,
};

/** Flash policies in idle. */
enum ti_cc14xx_flash_policy {
	/** Lower current. */
	TI_CC14XX_FLASH_POLICY_DISABLE_IN_IDLE = 0,
	/** Shortest turnaround. */
	TI_CC14XX_FLASH_POLICY_KEEP_ENABLED_IN_IDLE = 1,
};

/** Power settings of the device configuration. */
struct ti_cc14xx_power_cfg {
	/** Time in microseconds before standby after CS deassert. */
	uint16_t dwell_time_us;
	/** See @ref ti_cc14xx_power_policy. */
	uint8_t power_policy: 1;
	/** See @ref ti_cc14xx_flash_policy. */
	uint8_t flash_policy: 1;
	uint8_t reserved: 6;
} __packed;

/** Clock sources. */
enum ti_cc14xx_clock_config {
	/** RC oscillator, used at boot only: the radio does not work on it. */
	TI_CC14XX_CLOCK_RCOSC = 0,
	TI_CC14XX_CLOCK_XOSC = 1,
	TI_CC14XX_CLOCK_TCXO = 2,
};

/** Voltage sources. */
enum ti_cc14xx_voltage_config {
	TI_CC14XX_VOLTAGE_GLDO = 0,
	TI_CC14XX_VOLTAGE_DCDC = 1,
};

/** TCXO types. */
enum ti_cc14xx_tcxo_type {
	TI_CC14XX_TCXO_CLIPPED_SINE = 0,
	TI_CC14XX_TCXO_CMOS = 1,
};

/** Clock settings of the device configuration. */
struct ti_cc14xx_clock_settings {
	uint16_t q1_cap: 6;
	uint16_t q2_cap: 6;
	/** Crystal reference current, 0 to 8. */
	uint16_t xtal_iref: 4;
	/** See @ref ti_cc14xx_tcxo_type. */
	uint16_t tcxo_type: 1;
	/** TCXO wait delay in units of 16 us. */
	uint16_t tcxo_wait_delay: 12;
	uint16_t reserved: 3;
} __packed;

/** Device configuration, 16 bytes on the wire. */
struct ti_cc14xx_device_config {
	struct ti_cc14xx_dio_config dio_config;
	/** See @ref ti_cc14xx_clock_config. */
	uint8_t clock_config: 2;
	/** See @ref ti_cc14xx_voltage_config. */
	uint8_t voltage_config: 1;
	uint8_t reserved: 5;
	struct ti_cc14xx_power_cfg power_mode;
	/** See @ref ti_cc14xx_rf_mode. */
	uint8_t rf_mode;
	struct ti_cc14xx_clock_settings clock_settings;
} __packed;

/** Store the device configuration. */
struct ti_cc14xx_req_device_config_store {
	struct ti_cc14xx_req_header header;
	struct ti_cc14xx_device_config data;
} __packed;

/** Persist the device configuration to NV. */
struct ti_cc14xx_req_device_config_persist {
	struct ti_cc14xx_req_header header;
	/** Replace a persisted configuration; with 0 the request then fails. */
	uint8_t allow_replace: 1;
	uint8_t reserved: 7;
};

/**
 * Set up the DIOs.
 *
 * Fails with INVALID_STATE while a command runs or is scheduled.
 */
struct ti_cc14xx_req_dio_setup {
	struct ti_cc14xx_req_header header;
	struct ti_cc14xx_dio_config dio_config;
};

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_DRIVERS_MISC_TI_CC14XX_TI_CC14XX_PROTOCOL_H_ */
