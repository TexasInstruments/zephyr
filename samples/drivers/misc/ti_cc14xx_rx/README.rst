.. _ti_cc14xx_rx_sample:

TI CC14XX Transceiver RX Sample
###############################

Overview
********

This sample demonstrates the TI CC14XX transceiver driver RX functionality. The driver
communicates with the transceiver device using a 4-wire SPI bus with a
GPIO chip select and an additional interrupt pin (TRX_HOST_SPI_INT).
The sample configures the transceiver for the Wi-SUN FSK PHY mode 2b and
receives packets on 920.6 MHz with a repeating receive command. It logs the
RSSI of every received packet and the packet count every 5 seconds. The
:ref:`ti_cc14xx_tx_sample` transmits on the same frequency, so the two samples
work as a pair. A packet with more than 76 payload bytes, the length that
sample sends, is logged as too long.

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

   west build -b cc1352p1_launchxl samples/drivers/misc/ti_cc14xx_rx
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

   west build -b lp_mspm0g3519 samples/drivers/misc/ti_cc14xx_rx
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

   west build -b cc1352r1_launchxl samples/drivers/misc/ti_cc14xx_rx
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

   west build -b nrf52840dk/nrf52840 samples/drivers/misc/ti_cc14xx_rx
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

   <inf> main: TI CC14XX RX Sample Application
   <inf> main: TI CC14XX device is ready
   <inf> main: Transceiver opened
   <inf> main: NV erased
   <inf> main: Storing device config (clock source 1)...
   <inf> main: Configuration loaded successfully
   <inf> main: Starting RX operation...
   <inf> main: RX command started on 920600 kHz - listening for packets...
   <inf> main: Total packets received: 0
   <inf> main: RX packet #1 - RSSI: -45 dBm
   <inf> main: Total packets received: 1

An ``RX packet #N`` line for every packet shows that the transceiver is
receiving. A step that fails or times out logs an error and stops the sample.
