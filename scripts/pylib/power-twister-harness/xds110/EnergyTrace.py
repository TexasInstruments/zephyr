# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

"""
XDS110 EnergyTrace power probe driven through OpenOCD.

OpenOCD runs as a server for the duration of the test and is controlled with:

    xds110 et configure et <file>   select the capture file
    xds110 et capture <ms>          capture for the given time
    xds110 et decode                convert the capture to energytrace.data

Each command returns the prompt at once and prints its result later, so every command waits for
its result line. Each decoded record is 16 bytes: int64 timestamp (us), int32 current (nA) and
int32 ADC.
"""

import logging
import re
import shutil
import tempfile
from pathlib import Path

import numpy as np
from abstract.PowerMonitor import PowerMonitor
from xds110.EnergyTraceConfig import EnergyTraceConf
from xds110.EnergyTraceData import EnergyTraceData
from xds110.OpenOcdHandler import OpenOcdHandler, resolve_openocd

RECORD_DTYPE = np.dtype([('timestamp', '<i8'), ('current', '<i4'), ('adc', '<i4')])

CONFIGURE_TIMEOUT = 15  # seconds
RESULT_MARGIN = 15  # seconds added to the capture time while waiting for its result


class EnergyTraceError(Exception):
    """Raised for any failure of the EnergyTrace probe."""


class EnergyTrace(PowerMonitor):
    def __init__(self, openocd_path: str | None = None):
        """
        Initializes the EnergyTrace probe.

        :param openocd_path: OpenOCD with 'xds110 et' support, or None to look it up.
        """
        self.openocd_path = openocd_path
        self.energytrace_conf = EnergyTraceConf()
        self.energytrace_data = EnergyTraceData()
        self.handler = None
        self.workdir = None

    def connect(self, device_id: str | None = None):
        """Starts OpenOCD for the XDS110 with the given serial number."""
        self.workdir = Path(tempfile.mkdtemp(prefix='energytrace_'))
        self.handler = OpenOcdHandler(
            self.openocd_path or resolve_openocd(),
            self.energytrace_conf.openocd_config,
            self.workdir,
            serial=device_id,
        )
        try:
            self.handler.open()
        except Exception:
            self.disconnect()
            raise

    def init(self):
        """Configures the EnergyTrace capture."""
        self.__send_command(
            f'xds110 et configure et {self.energytrace_conf.capture_file}',
            result=r'Configured',
            timeout=CONFIGURE_TIMEOUT,
        )

    def disconnect(self):
        """Stops OpenOCD, which releases the XDS110, and removes the temporary files."""
        if self.handler:
            self.handler.close()
            self.handler = None
        if self.workdir:
            shutil.rmtree(self.workdir, ignore_errors=True)
            self.workdir = None

    def measure(self, time: float):
        """Captures for 'time' seconds, decodes the capture and writes the current to a CSV."""
        if self.handler is None:
            raise EnergyTraceError('Not connected: call connect() first.')

        timeout = time + RESULT_MARGIN
        decoded_file = self.workdir / self.energytrace_conf.decoded_file
        decoded_file.unlink(missing_ok=True)

        # Hold the DUT in reset, start the capture and release the reset, so that the boot is
        # captured. A debug session left over from flashing keeps the DUT from reaching its
        # lowest power state until it is reset.
        self.__send_command('adapter assert srst')
        self.handler.send_cmd(f'xds110 et capture {int(time * 1000)}')
        self.handler.receive_cmd()
        self.__send_command('adapter deassert srst')
        self.handler.receive_cmd(until=r'Captured \d+ bytes', timeout=timeout)
        reply = self.__send_command(
            'xds110 et decode', result=r'Decoded \d+ records', timeout=timeout
        )

        count = int(re.search(r'Decoded (\d+) records', reply).group(1))
        if count == 0:
            raise EnergyTraceError('EnergyTrace decode produced no records.')

        records = np.frombuffer(
            decoded_file.read_bytes(),
            dtype=RECORD_DTYPE,
            count=decoded_file.stat().st_size // RECORD_DTYPE.itemsize,
        )
        logging.info(f'Captured {len(records)} EnergyTrace records.')
        self.energytrace_data = EnergyTraceData()
        self.energytrace_data.data = records['current'] * self.energytrace_conf.current_unit

        if self.energytrace_conf.output_file:
            np.savetxt(self.energytrace_conf.output_file, self.energytrace_data.data, fmt='%.9e')

    def get_data(self, unit: str = EnergyTraceConf.MeasureUnit.RAW_DATA):
        data = self.energytrace_data.data
        if len(data) == 0:
            logging.info("No measurement available.")
            return None

        if unit == EnergyTraceConf.MeasureUnit.RAW_DATA:
            return data
        if unit == EnergyTraceConf.MeasureUnit.CURRENT_RMS:
            self.energytrace_data.current_RMS = float(np.sqrt(np.mean(np.square(data))))
            return self.energytrace_data.current_RMS
        if unit == EnergyTraceConf.MeasureUnit.POWER:
            duration = len(data) / self.energytrace_conf.sampling_rate
            self.energytrace_data.power = float(
                np.mean(data) * self.energytrace_conf.target_voltage * duration
            )
            return self.energytrace_data.power

        logging.error("Error: Unknown unit of requested data")
        return None

    def __send_command(self, command: str, result: str | None = None, timeout: float = 10) -> str:
        """
        Sends a command and waits for its reply.

        :param command: The OpenOCD command.
        :param result: Regular expression of the line that reports the command is done, or None
                       to wait for the prompt only.
        :return: The text received up to and including the result line.
        """
        if self.handler is None:
            raise EnergyTraceError('Not connected: call connect() first.')
        self.handler.send_cmd(command)
        return self.handler.receive_cmd(until=result, timeout=timeout)
