# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0
from dataclasses import dataclass

from abstract.MeasureUnit import MeasureUnit as _MeasureUnit


@dataclass
class EnergyTraceConf:
    MeasureUnit = _MeasureUnit

    openocd_config: str = 'board/ti_xds110et.cfg'
    capture_file: str = 'etcap.bin'
    decoded_file: str = 'energytrace.data'
    current_unit: float = 1e-9  # decoded current is in nanoamperes
    target_voltage: float = 3.3  # EnergyTrace does not report the supply voltage
    sampling_rate: int = 256000  # Hz, fixed by the XDS110
    output_file: str = None
