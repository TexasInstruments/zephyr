# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

FIXTURE_PREFIX = 'pm_probe:'
ENERGYTRACE_PROBE = 'xds110_energytrace'
POWERSHIELD_PROBE = 'stm_powershield'


def select_probe(fixtures) -> tuple[str, str | None]:
    """
    Select the power probe from the DUT's 'pm_probe:<value>' fixture.

    'pm_probe:xds110_energytrace' selects the XDS110 EnergyTrace probe. Any other value is
    the serial device path of an STM PowerShield.

    Returns:
    tuple -- (probe type, device path or None)
    """
    for fixture in fixtures:
        if fixture.startswith(FIXTURE_PREFIX):
            value = fixture[len(FIXTURE_PREFIX) :]
            if value == ENERGYTRACE_PROBE:
                return ENERGYTRACE_PROBE, None
            return POWERSHIELD_PROBE, value
    raise ValueError(f"DUT has no '{FIXTURE_PREFIX}<probe>' fixture")
