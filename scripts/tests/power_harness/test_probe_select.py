#!/usr/bin/env python3
# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0
"""Tests for selecting the power probe from the DUT's pm_probe fixture."""

import os
import sys

import pytest

ZEPHYR_BASE = os.getenv("ZEPHYR_BASE")
sys.path.insert(0, os.path.join(ZEPHYR_BASE, "scripts/pylib/power-twister-harness"))

from utils.ProbeSelect import select_probe  # noqa: E402


def test_select_probe_energytrace():
    assert select_probe(['usb', 'pm_probe:xds110_energytrace']) == ('xds110_energytrace', None)


def test_select_probe_powershield_keeps_serial_path():
    assert select_probe(['pm_probe:/dev/ttyACM1']) == ('stm_powershield', '/dev/ttyACM1')


def test_select_probe_requires_pm_probe_fixture():
    with pytest.raises(ValueError, match="pm_probe"):
        select_probe(['usb'])
