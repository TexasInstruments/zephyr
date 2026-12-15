.. _ti_cc14xx_time_sync_sample:

TI CC14XX Transceiver Time Sync Sample
######################################

Overview
********

This sample shows how a host schedules radio commands at a transceiver time.
The driver communicates with the transceiver device using a 4-wire SPI bus
with a GPIO chip select and an additional interrupt pin (TRX_HOST_SPI_INT).

The sample reads the transceiver time with ``ti_cc14xx_start_time_sync()``.
The driver reports ``TI_CC14XX_EVT_CAPTURE_HOST_TIME`` at the SPI chip select
deassert where the transceiver samples its time, so the sample captures the
host time there, then reports ``TI_CC14XX_EVT_RECEIVED_TRX_TIME`` with the
transceiver time. The sample logs the offset between both clocks.

It then transmits a 20-byte 2-GFSK packet on 868 MHz every 100 ms. Each
transmit command uses an absolute time trigger on the transceiver clock, so
the schedule needs no host time. Every 5 seconds the sample reads the time
again and logs the offset, which shows the drift between both clocks. The
transceiver time is 32 bits wide, so the offset is taken modulo 2^32.

.. note::

   One packet every 100 ms keeps the transmitter on air for more than 1% of
   the time. That is meant for a bench setup with a cable or a shielded box.
   Raise ``TX_INTERVAL_MS`` to meet the duty cycle limit of your region
   before the sample transmits over the air. Up to 4 seconds work with the
   step timeout of the sample.

Supported Hosts
***************

The CC14xx is a transceiver without an application processor of its own: any
MCU with an SPI controller and three GPIOs can host it. The board overlays
cover these hosts:

- CC1352P1 LaunchXL and CC1352R1 LaunchXL: SimpleLink hosts, wired to the
  BP-EM-CC1407P-SE.
- LP-MSPM0G3519: an MSPM0 host with the BP-EM-CC1407P-SE on BoosterPack
  Module 1. It is the reference host for the Wi-SUN FAN stack on the CC14xx.
- nRF52840 DK: a host outside TI, which shows that the driver uses only the
  Zephyr SPI and GPIO APIs.

Building and Running
********************

This sample can be built for any board that has SPI and GPIO support.
A device tree overlay must be provided to define the ti_cc14xx device node.

.. warning::

   By default the sample erases the configuration that the transceiver keeps
   in its flash, so that every run starts from a known state. Build with
   ``-DCONFIG_SAMPLE_TI_CC14XX_ERASE_NV=n`` to skip the erase. The sample then
   still stores and persists its own device and PHY configuration, so do not
   run it on a transceiver whose stored configuration must stay as it is.

For the CC1352P1 LaunchXL board:

.. code-block:: console

   west build -b cc1352p1_launchxl samples/drivers/misc/ti_cc14xx_time_sync
   west flash

The sample uses the following pin assignments on the CC1352P1 LaunchXL:
  - SPI0 SCLK: DIO10
  - SPI0 MISO: DIO8
  - SPI0 MOSI: DIO9
  - CS:        DIO11
  - RESET:     DIO18
  - INT:       DIO25

For the LP-MSPM0G3519 board with the CC14xx on BoosterPack Module 1:

.. code-block:: console

   west build -b lp_mspm0g3519 samples/drivers/misc/ti_cc14xx_time_sync
   west flash

The sample uses the following pin assignments on the LP-MSPM0G3519:
  - SPI1 SCLK: PB31 (BP pin 7)
  - SPI1 POCI: PB7  (BP pin 14)
  - SPI1 PICO: PB8  (BP pin 15)
  - CS:        PB6  (BP pin 18)
  - RESET:     PB4  (BP pin 36)
  - INT:       PA27 (BP pin 23)

For the CC1352R1 LaunchXL board:

.. code-block:: console

   west build -b cc1352r1_launchxl samples/drivers/misc/ti_cc14xx_time_sync
   west flash

The sample uses the following pin assignments on the CC1352R1 LaunchXL:
  - SPI0 SCLK: DIO10
  - SPI0 MISO: DIO8
  - SPI0 MOSI: DIO9
  - CS:        DIO11
  - RESET:     DIO18
  - INT:       DIO25

For the nRF52840 DK board (requires flying wires):

.. code-block:: console

   west build -b nrf52840dk/nrf52840 samples/drivers/misc/ti_cc14xx_time_sync
   west flash

The sample uses the following pin assignments on the nRF52840 DK:
  - SPI1 SCLK: P0.31 (Arduino A5)
  - SPI1 MOSI: P0.30 (Arduino A4)
  - SPI1 MISO: P0.29 (Arduino A3)
  - CS:        P0.28 (Arduino A2)
  - RESET:     P1.1  (Arduino D0)
  - INT:       P1.2  (Arduino D1)

For other boards, create a board overlay file that defines the SPI bus
and GPIO pins. The CS pin must be added to the SPI controller's cs-gpios
array at the index matching the device's reg property. Example:

.. code-block:: devicetree

   &spi1 {
       status = "okay";

       /* CS pins for each SPI device, indexed by reg property */
       cs-gpios = <&gpio0 7 GPIO_ACTIVE_LOW>;

       ti_cc14xx: ti_cc14xx@0 {
           compatible = "ti,cc14xx-trx";
           reg = <0>;
           spi-max-frequency = <4000000>;
           reset-gpios = <&gpio0 16 GPIO_ACTIVE_LOW>;
           trx-host-spi-int-gpios = <&gpio0 28 (GPIO_ACTIVE_LOW | GPIO_PULL_UP)>;
       };
   };

Testing with Twister
====================

The sample needs a transceiver on the board, so Twister only builds it by
default. To run it with ``--device-testing``, add the ``ti_cc14xx`` fixture
to the entry of that board in the hardware map. The test passes when the
line that the regular expression in ``sample.yaml`` describes appears on
the console.

Sample Output
=============

.. code-block:: console

   <inf> main: TI CC14XX Time Sync Sample Application
   <inf> main: Transceiver opened
   <inf> main: NV erased
   <inf> main: Storing device config (clock source 1)...
   <inf> main: RF mode set to PropFSK
   <inf> main: PHY configuration loaded
   <inf> main: Configuration persisted
   <inf> main: TX command stored
   <inf> main: Starting TX scheduling every 100 ms with periodic time sync
   <inf> main: Time sync #1: TRX time=152340 us, Host time=1203511 us, Offset=1051171 us
   <inf> main: TX packet #1 sent
   <inf> main: TX packet #2 sent

A step that fails or times out logs an error and stops the sample.
