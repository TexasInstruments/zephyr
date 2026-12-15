<!--
SPDX-License-Identifier: Apache-2.0
SPDX-FileCopyrightText: Copyright (c) 2026 Texas Instruments Incorporated
-->

# CC14xx radio settings

`rcl_settings.c` and `rcl_settings.h` hold the register settings that the
sample loads into the transceiver: the 2-GFSK PHY configuration. They are
generated code. Do not edit them by hand; regenerate them instead.

## Origin

| Item         | Value                                                   |
|--------------|---------------------------------------------------------|
| Tool         | SmartRF Studio 8, version 1.3.2.88                      |
| SDK          | SimpleLink CC140x PHY Settings 1.01.00                  |
| Device       | CC1407P, QFN32 5x5 RHB, revision A (1.0)                |
| Board        | BP-EM-CC1407P-SE                                        |
| PHY          | 779 - 930 MHz proprietary 2-GFSK, 50 kbps, 25 kHz dev, high performance |

## Exported PHY

SmartRF Studio marks the PHY as experimental.

- Run-time properties: 868.000 MHz, 5.0 dBm, dual sync word not enabled,
  whitening disabled.
- RF channel: center frequency 868.300 MHz, 50 kBaud, 25 kHz deviation,
  84.766 kHz RX filter bandwidth, 2-GFSK.
- Start of packet: 4 preamble bytes (10101010...), 32-bit sync word
  0x930B51DE, WaveMatch preamble and sync word margins of 8.
- Packet data: no encoding, 50 kbps.
- Packet format: 1-byte header with a variable 8-bit length field at bit 0,
  most significant bit first for header and payload.
- End of packet: 16-bit CRC, CC1101 compatible, including the header.

The sample uses 868.000 MHz with whitening disabled.

## Contents

- `LRF_mainRegConfig`: PHY register configuration, stored as configuration
  ID 1.
- `LRF_mainRegConfig_byteCount`: the size in bytes of the array.
- `TRX_txPowerLevels`: TX power levels of the PHY power table.
- `TRX_PHY_FEATURE_*`: PHY feature bits used in the `option_mask` of a radio
  command, for example `TRX_PHY_FEATURE_WHITENING_DISABLED`.

## Regenerating

1. Open SmartRF Studio 8 with the SimpleLink CC140x PHY settings installed.
2. Select the CC1407P device and the BP-EM-CC1407P-SE board.
3. Select the PHY listed above, set the properties listed above, and export
   the RCL settings.
4. Replace both files, then add the TI copyright and the
   `SPDX-License-Identifier: Apache-2.0` header at the top of each file.
   Include `<zephyr/drivers/misc/ti_cc14xx/ti_cc14xx_protocol.h>` instead of
   `TRX.h`, and use `struct ti_cc14xx_tx_power_levels` with the
   `num_entries`, `power_levels` and `dbm` fields for the power levels.
5. Convert the `//` comments to block comments within 100 columns. Split the
   register tables into column groups that repeat the register columns, and
   keep one configuration word per line.
6. Change `RF_CONFIG_REFERENCE` in `main.c`. The driver skips the store of a
   table whose reference is already on the transceiver, so with the old value
   a transceiver that persisted the old table keeps using it.
7. Rebuild the sample and check it on the air.
