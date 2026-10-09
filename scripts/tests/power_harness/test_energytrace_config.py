#!/usr/bin/env python3
# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0
"""Tests for the EnergyTrace probe configuration and data holders."""

import os
import sys

ZEPHYR_BASE = os.getenv("ZEPHYR_BASE")
sys.path.insert(0, os.path.join(ZEPHYR_BASE, "scripts/pylib/power-twister-harness"))

from abstract.MeasureUnit import MeasureUnit  # noqa: E402
from stm32l562e_dk.PowerShieldConfig import PowerShieldConf  # noqa: E402
from xds110.EnergyTraceConfig import EnergyTraceConf  # noqa: E402
from xds110.EnergyTraceData import EnergyTraceData  # noqa: E402


def test_measure_unit_values_match_powershield_contract():
    assert MeasureUnit.RAW_DATA == "rawdata"
    assert MeasureUnit.CURRENT_RMS == "current_rms"
    assert MeasureUnit.POWER == "power"


def test_powershield_and_energytrace_share_the_abstract_measure_unit():
    assert PowerShieldConf.MeasureUnit is MeasureUnit
    assert EnergyTraceConf.MeasureUnit is MeasureUnit


def test_conf_defaults():
    conf = EnergyTraceConf()

    assert conf.openocd_config == "board/ti_xds110et.cfg"
    assert conf.capture_file == "etcap.bin"
    assert conf.decoded_file == "energytrace.data"
    assert conf.current_unit == 1e-9
    assert conf.target_voltage == 3.3
    assert conf.sampling_rate == 256000


def test_conf_output_file_defaults_to_none_and_is_assignable():
    conf = EnergyTraceConf()
    assert conf.output_file is None

    conf.output_file = "/tmp/power_raw_data.csv"

    assert conf.output_file == "/tmp/power_raw_data.csv"


def test_data_starts_empty():
    data = EnergyTraceData()

    assert data.data == []
    assert data.current_RMS is None
    assert data.power is None
