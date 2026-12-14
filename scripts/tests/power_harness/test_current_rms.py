#!/usr/bin/env python3
# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0
"""Tests for the optional smoothing of the peak search in current_RMS."""

import os
import sys

import numpy as np
import pytest

ZEPHYR_BASE = os.getenv("ZEPHYR_BASE")
sys.path.insert(0, os.path.join(ZEPHYR_BASE, "scripts/pylib/power-twister-harness"))

from utils.UtilityFunctions import current_RMS  # noqa: E402

PHASE = 1000


def trace_with_pulses():
    """Three phases (1 mA, 10 uA, 2 mA), a 3 mA step at each change and 6 mA 2-sample pulses."""
    data = np.concatenate([np.full(PHASE, 1e-3), np.full(PHASE, 10e-6), np.full(PHASE, 2e-3)])
    for start in (PHASE, 2 * PHASE):
        data[start : start + 40] = 3e-3
    for pulse in range(1150, 1900, 100):
        data[pulse : pulse + 2] = 6e-3
    return data


def rms(data, **kwargs):
    return [
        round(float(x) * 1e3, 3)
        for x in current_RMS(
            data, trim=0, num_peaks=2, peak_height=0.0025, peak_distance=100, padding=60, **kwargs
        )
    ]


def test_without_smoothing_short_pulses_are_taken_as_peaks():
    result = rms(trace_with_pulses())

    assert result != [1.0, 0.01, 2.0]


def test_smoothing_ignores_pulses_shorter_than_the_window():
    data = trace_with_pulses()
    standby = data[PHASE + 60 : 2 * PHASE - 60]
    expected = [1.0, round(float(np.sqrt(np.mean(standby**2))) * 1e3, 3), 2.0]

    assert rms(data, smooth_window=11) == pytest.approx(expected, abs=0.01)


def test_smoothing_keeps_the_pulses_in_the_phase_rms():
    result = rms(trace_with_pulses(), smooth_window=11)

    assert result[1] > 0.5


def test_default_is_unchanged():
    data = trace_with_pulses()

    assert rms(data) == rms(data, smooth_window=1)


def test_even_window_is_rejected():
    with pytest.raises(ValueError, match="odd"):
        rms(trace_with_pulses(), smooth_window=10)
