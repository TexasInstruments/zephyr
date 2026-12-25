# Copyright: (c)  2025, Intel Corporation
# Copyright: (c)  2026, Texas Instruments Incorporated
import json
import logging

import pytest
from twister_harness import DeviceAdapter
from utils.ProbeSelect import ENERGYTRACE_PROBE, POWERSHIELD_PROBE, select_probe


def pytest_addoption(parser):
    parser.addoption('--testdata')


@pytest.fixture
def probe_class(probe_type, probe_path, dut: DeviceAdapter):
    if probe_type == POWERSHIELD_PROBE:
        from stm32l562e_dk.PowerShield import PowerShield

        probe = PowerShield()  # Instantiate the power monitor probe
        probe.connect(probe_path)
        probe.init()
    elif probe_type == ENERGYTRACE_PROBE:
        from xds110.EnergyTrace import EnergyTrace

        # The XDS110 that flashed the DUT is the one measuring it. The dut fixture has already
        # flashed the board, so OpenOCD can take the XDS110 now.
        probe = EnergyTrace()
        probe.connect(dut.device_config.id)
        probe.init()
    else:
        raise ValueError(f"Unknown probe type: {probe_type}")

    yield probe

    probe.disconnect()


@pytest.fixture(name='probe_type', scope='session')
def fixture_probe_type(dut: DeviceAdapter):
    return select_probe(dut.device_config.fixtures)[0]


@pytest.fixture(name='probe_path', scope='session')
def fixture_probe_path(dut: DeviceAdapter):
    return select_probe(dut.device_config.fixtures)[1]


@pytest.fixture(name='test_data', scope='session')
def fixture_test_data(request):
    # Get test data from the configuration and parse it into a dictionary
    measurements = request.config.getoption("--testdata")
    measurements = measurements.replace("'", '"')  # Ensure the data is properly formatted as JSON
    measurements_dict = json.loads(measurements)

    # Data validation
    required_keys = [
        'elements_to_trim',
        'min_peak_distance',
        'min_peak_height',
        'peak_padding',
        'measurement_duration',
        'num_of_transitions',
        'expected_rms_values',
        'tolerance_percentage',
    ]

    for key in required_keys:
        if key not in measurements_dict:
            logging.error(f"Missing required test data key: {key}")
            pytest.fail(f"Missing required test data key: {key}")

    return measurements_dict
