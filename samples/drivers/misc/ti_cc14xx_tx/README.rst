.. _ti_cc14xx_tx_sample:

TI CC14XX Transceiver TX Sample
################################

Overview
********

This sample demonstrates the TI CC14XX transceiver driver TX functionality. The driver
communicates with the transceiver device using a 4-wire SPI bus with a
GPIO chip select and an additional interrupt pin (TRX_HOST_SPI_INT).
The sample transmits RF packets at regular intervals.

Supported Hosts
***************

The CC14xx is a transceiver without an application processor of its own: any
MCU with an SPI controller and three GPIOs can host it. The board overlays
cover these hosts:

- LP-EM-CC2745R10-Q1, CC1352P1 LaunchXL and CC1352R1 LaunchXL: SimpleLink
  hosts, wired to the BP-EM-CC1407P-SE.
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

For the LP_EM_CC2745R10_Q1 board:

.. code-block:: console

   west build -b lp_em_cc2745r10_q1/cc2745r10_q1 samples/drivers/misc/ti_cc14xx_tx
   west flash

The sample uses the following pin assignments on the LP_EM_CC2745R10_Q1:
  - SPI0 SCLK: DIO3
  - SPI0 MISO: DIO4
  - SPI0 MOSI: DIO5
  - CS:        DIO7
  - RESET:     DIO16
  - INT:       DIO28

For the CC1352P1 LaunchXL board:

.. code-block:: console

   west build -b cc1352p1_launchxl samples/drivers/misc/ti_cc14xx_tx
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

   west build -b lp_mspm0g3519 samples/drivers/misc/ti_cc14xx_tx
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

   west build -b cc1352r1_launchxl samples/drivers/misc/ti_cc14xx_tx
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

   west build -b nrf52840dk/nrf52840 samples/drivers/misc/ti_cc14xx_tx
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

   <inf> main: TI CC14XX RF Packet TX Sample
   <inf> main: TI CC14XX device is ready
   <inf> main: Transceiver opened
   <inf> main: Erasing NV...
   <inf> main: NV erased successfully
   <inf> main: Storing device config (clock source 1, ...)...
   <inf> main: Persisting device config...
   <inf> main: Device config done
   <inf> main: Setting RF mode to Wi-SUN...
   <inf> main: RF mode set to Wi-SUN successfully
   <inf> main: Loading front-end configuration (...)...
   <inf> main: Front-end configuration loaded
   <inf> main: Loading Wi-SUN PHY configuration (...)...
   <inf> main: PHY configuration loaded successfully
   <inf> main: Persisting configuration...
   <inf> main: Configuration persisted successfully
   <inf> main: Creating TX command...
   <inf> main: TX command stored successfully
   <inf> main: Starting TX packet transmission loop...
   <inf> main: Transmitting on frequency 920600 kHz
   <inf> main: TX packet #1 sent successfully
   <inf> main: TX packet #2 sent successfully

A ``TX packet #N sent successfully`` line every 500 ms shows that the
transceiver is transmitting. A step that fails or times out logs an error and
stops the sample.
