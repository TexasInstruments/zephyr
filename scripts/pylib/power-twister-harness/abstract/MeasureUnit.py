# Copyright: (c)  2025, Intel Corporation
# Author: Arkadiusz Cholewinski <arkadiuszx.cholewinski@intel.com>


class MeasureUnit:
    """
    Class representing measure units.
    """

    VOLTAGE = "voltage"  # Target Volatege
    CURRENT_RMS = "current_rms"  # Current RMS value
    POWER = "power"  # Total power consumption
    RAW_DATA = "rawdata"  # Get Raw Data (current probes)
