.. zephyr:board:: lp_em_cc2341r10

Overview
********

The Texas Instruments CC2341R10 LaunchPad™ (LP_EM_CC2341R10) is a
development kit for the SimpleLink™ multi-Standard CC2341R10 wireless MCU.

See the `TI CC2341R10 LaunchPad Product Page`_ for details.

Hardware
********

The CC2341R10 LaunchPad™ development kit features the CC2341R10 wireless MCU.
The board is equipped with two LEDs, two push buttons and BoosterPack connectors
for expansion.

The CC2341R10 wireless MCU has a 48 MHz Arm® Cortex®-M0+ SoC and an
integrated 2.4 GHz transceiver supporting multiple protocols including Bluetooth®
Low Energy and IEEE® 802.15.4.

See the `TI CC2341R10 Product Page`_ for additional details.

Supported Features
==================

.. zephyr:board-supported-hw::

Connections and IOs
===================

All I/O signals are accessible from the BoosterPack connectors. Pin function
aligns with the LaunchPad standard.

+-------+-----------+----------------------------------------------------+
| Pin   | Function  | Usage                                              |
+=======+===========+====================================================+
| DIO0  | I2C0_SDA  | I2C SDA                                            |
+-------+-----------+----------------------------------------------------+
| DIO1  | ANALOG_IO | ADC4; UART RTS with the flow control overlay       |
+-------+-----------+----------------------------------------------------+
| DIO2  | ANALOG_IO | ADC3; UART CTS with the flow control overlay       |
+-------+-----------+----------------------------------------------------+
| DIO5  | ANALOG_IO | ADC2 (adc0 channel 2)                              |
+-------+-----------+----------------------------------------------------+
| DIO6  | GPIO      | SPI flash chip select                              |
+-------+-----------+----------------------------------------------------+
| DIO7  | GPIO      | Green LED                                          |
+-------+-----------+----------------------------------------------------+
| DIO8  | PWM       | PWM0 (LGPT0 channel 0)                             |
+-------+-----------+----------------------------------------------------+
| DIO9  | GPIO      |                                                    |
+-------+-----------+----------------------------------------------------+
| DIO10 | GPIO      | Comparator output (comparator disabled by default) |
+-------+-----------+----------------------------------------------------+
| DIO11 | SPI_CSN   | BoosterPack SPI CS (not muxed by default)          |
+-------+-----------+----------------------------------------------------+
| DIO12 | SPI_POCI  | SPI POCI                                           |
+-------+-----------+----------------------------------------------------+
| DIO13 | SPI_PICO  | SPI PICO                                           |
+-------+-----------+----------------------------------------------------+
| DIO14 | GPIO      | Red LED                                            |
+-------+-----------+----------------------------------------------------+
| DIO15 | GPIO      |                                                    |
+-------+-----------+----------------------------------------------------+
| DIO18 | SPI_CLK   | SPI CLK                                            |
+-------+-----------+----------------------------------------------------+
| DIO19 | GPIO      | Button 2                                           |
+-------+-----------+----------------------------------------------------+
| DIO20 | UART0_TX  | UART TX                                            |
+-------+-----------+----------------------------------------------------+
| DIO21 | ANALOG_IO | Comparator input (comparator disabled by default)  |
+-------+-----------+----------------------------------------------------+
| DIO22 | UART0_RX  | UART RX                                            |
+-------+-----------+----------------------------------------------------+
| DIO23 | GPIO      | Button 1                                           |
+-------+-----------+----------------------------------------------------+
| DIO24 | I2C0_SCL  | I2C SCL                                            |
+-------+-----------+----------------------------------------------------+
| DIO25 | GPIO      |                                                    |
+-------+-----------+----------------------------------------------------+

Programming and Debugging
*************************

.. zephyr:board-supported-runners::

The LP_EM_CC2341R10 requires an external debug probe such as the LP-XDS110 or
LP-XDS110ET. The board is flashed and debugged through OpenOCD with the TI
``ti_lp_em_cc2341.cfg`` board configuration.

The console uses UART0 (TX on DIO20, RX on DIO22) at 115200 baud, which is
connected to the virtual COM port of the XDS110 debug probe. Open it with a
terminal program of your choice, for example:

.. code-block:: console

   $ microcom -p <tty_device>

Replace :code:`<tty_device>` with the port of the XDS110 application/user UART.
For example, :code:`/dev/ttyACM0`.

Flashing
========

Applications for the ``CC2341R10 LaunchPad`` board configuration can be built and
flashed in the usual way (see :ref:`build_an_application` and
:ref:`application_run` for more details).

Here is an example for the :zephyr:code-sample:`hello_world` application.

.. zephyr-app-commands::
   :zephyr-app: samples/hello_world
   :board: lp_em_cc2341r10
   :goals: build flash

Debugging
=========

You can debug an application in the usual way. Here is an example for the
:zephyr:code-sample:`hello_world` application.

.. zephyr-app-commands::
   :zephyr-app: samples/hello_world
   :board: lp_em_cc2341r10
   :goals: debug

References
**********

.. _TI CC2341R10 LaunchPad Product Page:
   https://www.ti.com/tool/LP-EM-CC2341R10

.. _TI CC2341R10 Product Page:
   https://www.ti.com/product/CC2341R10
