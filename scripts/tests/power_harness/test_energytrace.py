#!/usr/bin/env python3
# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0
"""
Tests for the XDS110 EnergyTrace power probe.

The probe is exercised against a fake ``openocd`` executable which serves the OpenOCD telnet
protocol and implements the asynchronous ``xds110 et`` commands: the prompt returns at once and
the result line follows later. A decode sent before the capture has finished yields no records.
"""

import os
import stat
import sys
import tempfile

import pytest

ZEPHYR_BASE = os.getenv("ZEPHYR_BASE")
sys.path.insert(0, os.path.join(ZEPHYR_BASE, "scripts/pylib/power-twister-harness"))

from abstract.PowerMonitor import PowerMonitor  # noqa: E402
from xds110.EnergyTrace import EnergyTrace, EnergyTraceError  # noqa: E402
from xds110.EnergyTraceConfig import EnergyTraceConf  # noqa: E402

MeasureUnit = EnergyTraceConf.MeasureUnit

FAKE_OPENOCD = """\
#!{python}
import os
import socket
import sys
import threading
import time

import numpy as np

args = sys.argv[1:]
if "FAKE_EXIT_EARLY" in os.environ:
    print("Error: no XDS110 found", file=sys.stderr)
    sys.exit(1)

port = None
for i, arg in enumerate(args):
    if arg == "-c" and args[i + 1].startswith("telnet_port"):
        port = int(args[i + 1].split()[1])

dtype = np.dtype([("timestamp", "<i8"), ("current", "<i4"), ("adc", "<i4")])
server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", port))
server.listen(1)
log = open("commands.log", "a", buffering=1)
log.write("args " + " ".join(args) + "\\n")
state = {"ms": 0, "captured_at": 0.0}

conn, _ = server.accept()


def later(delay, text):
    threading.Timer(delay, lambda: conn.sendall(text.encode())).start()


conn.sendall(b"\\xff\\xfb\\x01\\xff\\xfb\\x03Open On-Chip Debugger\\r\\n> ")
buf = b""
while True:
    data = conn.recv(4096)
    if not data:
        break
    buf += data
    while b"\\n" in buf:
        line, buf = buf.split(b"\\n", 1)
        cmd = line.decode().strip()
        log.write(cmd + "\\n")
        echo = cmd.encode() + b"\\r\\n"
        if cmd == "shutdown":
            conn.sendall(echo)
            sys.exit(0)
        conn.sendall(echo + b"> ")
        if cmd.startswith("xds110 et configure"):
            later(0.2, "EnergyTrace: Configured\\r\\n")
        elif cmd.startswith("xds110 et capture"):
            ms = int(cmd.split()[-1])
            state["ms"] = ms
            state["captured_at"] = time.time() + 0.3
            later(0.3, f"EnergyTrace: Captured {ms * 256 * 16} bytes in {ms} ms\\r\\n")
        elif cmd == "xds110 et decode":
            done = time.time() >= state["captured_at"] and "FAKE_NO_DATA" not in os.environ
            n = state["ms"] * 256 if done else 0
            if n:
                rec = np.zeros(n, dtype=dtype)
                rec["timestamp"] = np.arange(n) * 4
                rec["current"] = 2000
                rec["adc"] = 7
                open("energytrace.data", "wb").write(rec.tobytes() + b"\\x01\\x02\\x03")
            later(0.05, f"EnergyTrace: Decoded {n} records\\r\\n")
"""


@pytest.fixture
def fake_openocd(tmp_path):
    bin_dir = tmp_path / "bin"
    bin_dir.mkdir()
    path = bin_dir / "openocd"
    path.write_text(FAKE_OPENOCD.replace("{python}", sys.executable))
    path.chmod(path.stat().st_mode | stat.S_IEXEC)
    return path


@pytest.fixture
def probe(fake_openocd):
    p = EnergyTrace(openocd_path=str(fake_openocd))
    p.connect("LS4205QM")
    p.init()
    yield p
    p.disconnect()


def commands(probe):
    log = (probe.workdir / "commands.log").read_text().splitlines()
    return [line for line in log if line.startswith(("xds110", "adapter"))]


def test_is_a_power_monitor():
    assert issubclass(EnergyTrace, PowerMonitor)


def test_connect_starts_openocd_for_the_given_xds110(probe):
    first = (probe.workdir / "commands.log").read_text().splitlines()[0]

    assert "board/ti_xds110et.cfg" in first
    assert "adapter serial LS4205QM" in first


def test_connect_declares_the_reset_line(probe):
    first = (probe.workdir / "commands.log").read_text().splitlines()[0]

    assert "reset_config srst_only" in first


def test_init_configures_energytrace_capture_file(probe):
    assert commands(probe) == ["xds110 et configure et etcap.bin"]


def test_measure_resets_the_dut_while_the_capture_runs(probe):
    probe.measure(2)

    assert commands(probe) == [
        "xds110 et configure et etcap.bin",
        "adapter assert srst",
        "xds110 et capture 2000",
        "adapter deassert srst",
        "xds110 et decode",
    ]


def test_measure_waits_for_the_asynchronous_capture_to_finish(probe):
    probe.measure(1)

    assert len(probe.get_data()) == 256 * 1000


def test_get_data_returns_current_in_amps(probe):
    probe.measure(1)

    data = probe.get_data(MeasureUnit.RAW_DATA)

    assert data[0] == pytest.approx(2000e-9)
    assert data[-1] == pytest.approx(2000e-9)


def test_get_data_defaults_to_raw_data(probe):
    probe.measure(1)

    assert len(probe.get_data()) == len(probe.get_data(MeasureUnit.RAW_DATA))


def test_get_data_current_rms(probe):
    probe.measure(1)

    assert probe.get_data(MeasureUnit.CURRENT_RMS) == pytest.approx(2000e-9)


def test_get_data_power_is_energy_over_the_capture(probe):
    probe.measure(1)

    expected = 2000e-9 * probe.energytrace_conf.target_voltage * 1.0

    assert probe.get_data(MeasureUnit.POWER) == pytest.approx(expected)


def test_get_data_before_measure_is_none(probe):
    assert probe.get_data() is None


def test_measure_writes_one_current_per_row_to_output_file(probe, tmp_path):
    probe.energytrace_conf.output_file = str(tmp_path / "power_raw_data.csv")

    probe.measure(1)

    rows = (tmp_path / "power_raw_data.csv").read_text().splitlines()
    assert len(rows) == 256 * 1000
    assert float(rows[0]) == pytest.approx(2000e-9)


def test_measure_without_output_file_still_returns_data(probe):
    assert probe.energytrace_conf.output_file is None

    probe.measure(1)

    assert len(probe.get_data()) == 256 * 1000


def test_second_measure_replaces_the_first(probe):
    probe.measure(1)
    probe.measure(2)

    assert len(probe.get_data()) == 256 * 2000


def test_measure_fails_when_decode_yields_no_records(probe, monkeypatch):
    monkeypatch.setenv("FAKE_NO_DATA", "1")
    p = EnergyTrace(openocd_path=probe.handler.openocd_path)
    p.connect("LS4205QM")
    p.init()
    try:
        with pytest.raises(EnergyTraceError, match="no records"):
            p.measure(1)
    finally:
        p.disconnect()


def test_measure_before_connect_raises():
    with pytest.raises(EnergyTraceError, match="connect"):
        EnergyTrace().measure(1)


def test_disconnect_stops_openocd_and_removes_workdir(fake_openocd):
    p = EnergyTrace(openocd_path=str(fake_openocd))
    p.connect("LS4205QM")
    workdir = p.workdir
    process = p.handler._process

    p.disconnect()

    assert process.poll() is not None
    assert not workdir.exists()


def test_disconnect_is_idempotent(fake_openocd):
    p = EnergyTrace(openocd_path=str(fake_openocd))
    p.connect("LS4205QM")

    p.disconnect()
    p.disconnect()


def test_failed_connect_leaves_no_workdir(fake_openocd, tmp_path, monkeypatch):
    scratch = tmp_path / "scratch"
    scratch.mkdir()
    monkeypatch.setattr(tempfile, "tempdir", str(scratch))
    monkeypatch.setenv("FAKE_EXIT_EARLY", "1")
    p = EnergyTrace(openocd_path=str(fake_openocd))

    with pytest.raises(Exception, match="exited"):
        p.connect("LS4205QM")

    assert list(scratch.iterdir()) == []
