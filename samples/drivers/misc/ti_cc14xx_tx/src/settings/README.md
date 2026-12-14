<!--
SPDX-License-Identifier: Apache-2.0
SPDX-FileCopyrightText: Copyright (c) 2026 Texas Instruments Incorporated
-->

# CC14xx radio settings

`rcl_settings_wisun.c` and `rcl_settings_wisun.h` hold the register settings
that the sample loads into the transceiver: the front-end configuration (PA
power tables) and the Wi-SUN PHY configuration. They are generated code. Do
not edit them by hand; regenerate them instead.

## Origin

| Item         | Value                                                   |
|--------------|---------------------------------------------------------|
| Tool         | SmartRF Studio 8, version 0.6.0.466                     |
| SDK          | SimpleLink CC1407 SDK 01.10.00.18                       |
| Device       | CC1407P, QFN40 5x5 RKP, revision A (1.0)                |
| Board        | BP-EM-CC1407P-SE                                        |
| PHY          | Wi-SUN multi-PHY code export (abbreviation `wisun`)     |

## Exported PHY

SUN FSK, 779 - 930 MHz, IEEE 802.15.4 SUN FSK, Wi-SUN Japan:

- FSK operating modes 1a, 1b, 2a, 2b FAN, 3, 4a, 4b and 5 are included.
- FEC in TX: off and on are included; the sample uses off.
- The sample uses mode 2b FAN (100 kbps, modulation index 1.0) with the FAN
  compliant preamble, at 920.600 MHz and 14.0 dBm.

SUN OFDM, 779 - 930 MHz, IEEE 802.15.4 SUN OFDM, Wi-SUN Japan:

- Options 1, 2, 3 (MCS0, MCS1-6) and 4 (MCS0-1, MCS2-6) are included.
- The export default is option 3, MCS6 (600 kbps) at 920.600 MHz and 22.0 dBm
  on the high-output PA. The sample transmits FSK only.

SmartRF Studio marks both PHYs as experimental in this SDK version.

## Contents

- `LRF_frontendRegConfig_wisun`: front-end register configuration. The sample
  stores it as configuration ID 0 (`TI_CC14XX_CONFIG_ID_FRONTEND`).
- `LRF_mainRegConfig_wisun`: PHY register configuration, stored as
  configuration ID 1.
- `*_byteCount`: the size in bytes of each array.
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
   `TRX.h`. Use `struct ti_cc14xx_tx_power_levels` with the `num_entries`,
   `power_levels` and `dbm` fields for the power levels, and the
   `TI_CC14XX_DIO*`, `TI_CC14XX_CLOCK_XOSC` and `TI_CC14XX_RF_MODE_SUN` values
   for the DIO, clock and RF mode macros.
5. Convert the `//` comments to block comments within 100 columns. Split the
   register tables into column groups that repeat the register columns, and
   keep one configuration word per line.
6. Rebuild the sample and check that the TX loop reports sent packets.
