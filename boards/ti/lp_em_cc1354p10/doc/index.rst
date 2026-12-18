.. zephyr:board:: lp_em_cc1354p10_1

Overview
********

The Texas Instruments LP-EM-CC1354P10 LaunchPad™ is a development kit for the SimpleLink™
CC1354P10 wireless MCU. This page covers the two board variants of the kit:

* ``lp_em_cc1354p10_1``
* ``lp_em_cc1354p10_6``

Both variants share one devicetree and one board configuration.

See the `TI LP-EM-CC1354P10 Product Page`_ for details.

Hardware
********

The LaunchPad™ features the CC1354P10 wireless MCU. The board has two LEDs, two push buttons,
BoosterPack connectors for expansion and an on-board debug probe. An on-board SKY13317 antenna
switch selects the RF path for the PHY in use.

The CC1354P10 has a 48 MHz Arm® Cortex®-M33 core with 1 MB of flash and 256 KB of RAM. Its
integrated radio supports multiple protocols, including IEEE® 802.15.4 on 2.4 GHz and on Sub-1 GHz.

See the `TI CC1354P10 Product Page`_ for additional details.

Supported Features
==================

.. zephyr:board-supported-hw::

Radio support
-------------

The radio core runs one PHY at a time, so an application selects the band at build time.

* 2.4 GHz IEEE 802.15.4 (O-QPSK) is the default. The driver is
  :kconfig:option:`CONFIG_IEEE802154_CC13X4_CC26X4`.
* Sub-1 GHz IEEE 802.15.4 (O-QPSK, 915 MHz, channels 1 to 10) is selected with a separate
  devicetree overlay. The driver is :kconfig:option:`CONFIG_IEEE802154_CC13X4_CC26X4_SUB_GHZ`.

Only the 915 MHz band and the standard power amplifier are supported.

Connections and IOs
===================

All I/O signals are accessible from the BoosterPack connectors. The pins used by the board
configuration are:

+-------+-----------+--------------------------------------------+
| Pin   | Function  | Usage                                      |
+=======+===========+============================================+
| DIO3  | GPIO      | Antenna switch, PA path                    |
+-------+-----------+--------------------------------------------+
| DIO4  | UART1_RX  | UART 1 RX                                  |
+-------+-----------+--------------------------------------------+
| DIO5  | UART1_TX  | UART 1 TX                                  |
+-------+-----------+--------------------------------------------+
| DIO6  | GPIO      | Red LED (``led0``)                         |
+-------+-----------+--------------------------------------------+
| DIO7  | GPIO      | Green LED (``led1``)                       |
+-------+-----------+--------------------------------------------+
| DIO12 | UART0_RX  | UART 0 RX                                  |
+-------+-----------+--------------------------------------------+
| DIO13 | UART0_TX  | UART 0 TX                                  |
+-------+-----------+--------------------------------------------+
| DIO14 | GPIO      | Push button 2 (``sw1``)                    |
+-------+-----------+--------------------------------------------+
| DIO15 | GPIO      | Push button 1 (``sw0``)                    |
+-------+-----------+--------------------------------------------+
| DIO34 | GPIO      | Antenna switch, 2.4 GHz path               |
+-------+-----------+--------------------------------------------+
| DIO35 | GPIO      | Antenna switch, Sub-1 GHz path             |
+-------+-----------+--------------------------------------------+

The antenna switch pins are driven by the board, so do not use them in an application.

System Clock
============

The CC1354P10 runs at 48 MHz.

Serial Port
===========

The board configuration has two UARTs at 115200 baud.

* ``uart0`` is the console and the shell of most samples.
* ``uart1`` is the console of the OpenThread co-processor sample. That sample uses ``uart0`` for
  the host link.

Programming and Debugging
*************************

.. zephyr:board-supported-runners::

The board is flashed and debugged with its on-board debug probe, using OpenOCD (the default
runner) or J-Link.

The CC13x4 support is not in the OpenOCD of the Zephyr SDK. Use the OpenOCD from TI and set
``TI_OPENOCD_INSTALL_DIR`` to its installation directory.

The flash holds the CCFG at address 0x50000000, far from the flash at address 0x0, so a raw binary
is not built. Flash the ``.hex`` or the ``.elf`` file.

Flashing
========

Applications for the LP-EM-CC1354P10 can be built and flashed in the usual way (see
:ref:`build_an_application` and :ref:`application_run` for more details).

Here is an example for the :zephyr:code-sample:`hello_world` application.

.. zephyr-app-commands::
   :zephyr-app: samples/hello_world
   :board: lp_em_cc1354p10_1
   :goals: build flash

Use ``lp_em_cc1354p10_6`` as the board for the second variant.

Debugging
=========

You can debug an application in the usual way. Here is an example for the
:zephyr:code-sample:`hello_world` application.

.. zephyr-app-commands::
   :zephyr-app: samples/hello_world
   :board: lp_em_cc1354p10_1
   :goals: debug

OpenThread
**********

The board runs the OpenThread samples on both bands. The board configuration files of each sample
are picked up automatically.

Shell
=====

The :zephyr:code-sample:`openthread-shell` sample builds a full Thread device (FTD) on 2.4 GHz.
The device does not start Thread by itself. Start it with the shell commands.

.. zephyr-app-commands::
   :zephyr-app: samples/net/openthread/shell
   :board: lp_em_cc1354p10_1
   :goals: build flash

To change the build:

* Minimal Thread Device (MTD): add ``-DEXTRA_CONF_FILE=overlay-mtd.conf``.
* Sub-1 GHz: add ``-DEXTRA_DTC_OVERLAY_FILE=overlay-subghz.overlay`` and
  ``-DEXTRA_CONF_FILE=overlay-subghz.conf``.

To combine MTD and Sub-1 GHz, give ``EXTRA_CONF_FILE`` both files separated by a semicolon.

Co-processor
============

The :zephyr:code-sample:`openthread-coprocessor` sample runs as a Radio Co-Processor (RCP) or as a
Network Co-Processor (NCP) for an OpenThread Border Router host. The host connects to ``uart0``.

* RCP: add ``-DEXTRA_CONF_FILE=overlay-rcp.conf``.
* NCP: build without the RCP overlay. The infrastructure interface is built in, because the
  border router agent needs it.
* NCP as a Minimal Thread Device: add ``-DEXTRA_CONF_FILE=overlay-mtd.conf``. It joins a network
  as a child and has no border routing.
* Sub-1 GHz: add ``-DEXTRA_DTC_OVERLAY_FILE=overlay-subghz.overlay`` and
  ``-DEXTRA_CONF_FILE=overlay-subghz.conf``. It applies to the RCP and the NCP.

.. zephyr-app-commands::
   :zephyr-app: samples/net/openthread/coprocessor
   :board: lp_em_cc1354p10_1
   :gen-args: -DEXTRA_CONF_FILE=overlay-rcp.conf
   :goals: build flash

References
**********

.. _TI LP-EM-CC1354P10 Product Page:
   https://www.ti.com/tool/LP-EM-CC1354P10

.. _TI CC1354P10 Product Page:
   https://www.ti.com/product/CC1354P10
