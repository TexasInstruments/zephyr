<!--
SPDX-License-Identifier: Apache-2.0
SPDX-FileCopyrightText: Copyright (c) 2026 Texas Instruments Incorporated
-->

# CC14xx radio settings

`rcl_settings_wisun.c` and `rcl_settings_wisun.h` hold the register settings
that the sample loads into the transceiver: the Wi-SUN PHY configuration. They
are generated code. Do not edit them by hand; regenerate them instead.

## Origin

| Item         | Value                                                   |
|--------------|---------------------------------------------------------|
| Tool         | SmartRF Studio 8, version 0.6.0.419                     |
| SDK          | SimpleLink CC1407 SDK 9.20.01.23                        |
| Device       | CC1407P, QFN32 5x5 RHB, revision A (1.0)                |
| Board        | BP-EM-CC1407P-SE                                        |
| PHY          | Wi-SUN multi-PHY code export (abbreviation `wisun`)     |

## Exported PHY

SUN FSK, 779 - 930 MHz, IEEE 802.15.4 SUN FSK, Wi-SUN Japan:

- FSK operating modes 1a, 1b, 2a, 2b FAN, 3, 4a, 4b and 5 are included.
- FEC in TX: off and on are included; the export default is off.
- The export defaults are mode 2b FAN (100 kbps, modulation index 1.0) with
  the FAN compliant preamble, at 920.600 MHz and 5.0 dBm. The sample receives
  mode 2b FAN at 920.600 MHz.

SUN OFDM, 779 - 930 MHz, IEEE 802.15.4 SUN OFDM, Wi-SUN Japan:

- Options 1, 2, 3 (MCS0, MCS1-6) and 4 (MCS0-1, MCS2-6) are included.
- The export default is option 3, MCS6, at 920.600 MHz. The sample receives
  FSK only.

SmartRF Studio marks both PHYs as experimental in this SDK version.

## Contents

- `LRF_mainRegConfig_wisun`: PHY register configuration, stored as
  configuration ID 1.
- `LRF_mainRegConfig_wisun_byteCount`: the size in bytes of the array.
- `TRX_txPowerLevels_wisun`: TX power levels of the PHY power table.
- `TRX_PHY_FEATURE_*_WISUN`: PHY feature bits used in the `option_mask` of a
  radio command, for example `TRX_PHY_FEATURE_FSK_MODE_2B_WISUN`.

## Regenerating

1. Open SmartRF Studio 8 with the SimpleLink CC1407 SDK installed.
2. Select the CC1407P device and the BP-EM-CC1407P-SE board.
3. Select the Wi-SUN multi-PHY code export, set the properties listed above,
   and export the RCL settings with the PHY abbreviation `wisun`.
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
7. Rebuild the sample and check that it reports received packets.
