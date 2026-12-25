#!/usr/bin/env python3
# Copyright (c) 2026 Texas Instruments Incorporated
#
# SPDX-License-Identifier: Apache-2.0
"""
Tests for the OpenOCD process and telnet handler.

The handler is exercised against a fake ``openocd`` executable which serves the
OpenOCD telnet protocol, including a late line that arrives after the prompt.
"""

import os
import stat
import sys

import pytest

ZEPHYR_BASE = os.getenv("ZEPHYR_BASE")
sys.path.insert(0, os.path.join(ZEPHYR_BASE, "scripts/pylib/power-twister-harness"))

import xds110.OpenOcdHandler as handler_module  # noqa: E402
from xds110.OpenOcdHandler import OpenOcdError, OpenOcdHandler, resolve_openocd  # noqa: E402

FAKE_OPENOCD = """\
#!{python}
import os
import socket
import sys
import time

args = sys.argv[1:]
if "FAKE_EXIT_EARLY" in os.environ:
    print("Error: no XDS110 found", file=sys.stderr)
    sys.exit(1)

port = None
for i, arg in enumerate(args):
    if arg == "-c" and args[i + 1].startswith("telnet_port"):
        port = int(args[i + 1].split()[1])

server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", port))
server.listen(1)
log = open("commands.log", "a", buffering=1)
log.write("args " + " ".join(args) + "\\n")

conn, _ = server.accept()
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
        elif cmd == "bogus":
            conn.sendall(echo + b"Error: unknown command\\r\\n> ")
        elif cmd == "hello":
            conn.sendall(echo + b"world\\r\\n> ")
        elif cmd == "async":
            conn.sendall(echo + b"> ")
            time.sleep(0.3)
            conn.sendall(b"late line done\\r\\n")
        else:
            conn.sendall(echo + b"> ")
"""


@pytest.fixture
def fake_openocd(tmp_path):
    path = tmp_path / "openocd"
    path.write_text(FAKE_OPENOCD.replace("{python}", sys.executable))
    path.chmod(path.stat().st_mode | stat.S_IEXEC)
    return path


@pytest.fixture
def workdir(tmp_path):
    path = tmp_path / "work"
    path.mkdir()
    return path


@pytest.fixture
def handler(fake_openocd, workdir):
    h = OpenOcdHandler(str(fake_openocd), "board/ti_xds110et.cfg", workdir, serial="LS4205QM")
    h.open()
    yield h
    h.close()


def test_open_launches_openocd_with_config_serial_and_telnet_port(handler, workdir):
    first = (workdir / "commands.log").read_text().splitlines()[0]

    assert "-f board/ti_xds110et.cfg" in first
    assert "-c adapter serial LS4205QM" in first
    assert f"-c telnet_port {handler.port}" in first


def test_open_runs_openocd_in_workdir(handler, workdir):
    assert (workdir / "commands.log").exists()


def test_open_without_serial_omits_adapter_serial(fake_openocd, workdir):
    h = OpenOcdHandler(str(fake_openocd), "board/ti_xds110et.cfg", workdir)
    h.open()
    try:
        assert "adapter serial" not in (workdir / "commands.log").read_text()
    finally:
        h.close()


def test_is_open_follows_lifecycle(fake_openocd, workdir):
    h = OpenOcdHandler(str(fake_openocd), "x.cfg", workdir)
    assert not h.is_open()

    h.open()
    assert h.is_open()

    h.close()
    assert not h.is_open()


def test_receive_cmd_returns_reply_without_echo_and_prompt(handler):
    handler.send_cmd("hello")

    assert handler.receive_cmd() == "world"


def test_receive_cmd_returns_empty_reply_for_silent_command(handler):
    handler.send_cmd("quiet")

    assert handler.receive_cmd() == ""


def test_receive_cmd_raises_on_openocd_error(handler):
    handler.send_cmd("bogus")

    with pytest.raises(OpenOcdError, match="unknown command"):
        handler.receive_cmd()


def test_receive_cmd_waits_for_late_line_after_prompt(handler):
    handler.send_cmd("async")
    handler.receive_cmd()

    reply = handler.receive_cmd(until=r"late line done", timeout=5)

    assert "late line done" in reply


def test_receive_cmd_times_out_waiting_for_missing_line(handler):
    handler.send_cmd("hello")
    handler.receive_cmd()

    with pytest.raises(OpenOcdError, match="Timed out"):
        handler.receive_cmd(until=r"never appears", timeout=0.5)


def test_open_fails_with_log_when_openocd_exits(fake_openocd, workdir, monkeypatch):
    monkeypatch.setenv("FAKE_EXIT_EARLY", "1")
    h = OpenOcdHandler(str(fake_openocd), "x.cfg", workdir, startup_timeout=5)

    with pytest.raises(OpenOcdError, match="exited") as excinfo:
        h.open()

    assert "no XDS110 found" in str(excinfo.value)
    assert not h.is_open()


def test_open_fails_when_server_never_listens(tmp_path, workdir):
    sleeper = tmp_path / "sleeper"
    sleeper.write_text(f"#!{sys.executable}\nimport time\ntime.sleep(30)\n")
    sleeper.chmod(sleeper.stat().st_mode | stat.S_IEXEC)
    h = OpenOcdHandler(str(sleeper), "x.cfg", workdir, startup_timeout=0.5)

    with pytest.raises(OpenOcdError, match="connect"):
        h.open()

    assert not h.is_open()


def test_close_shuts_down_openocd(fake_openocd, workdir):
    h = OpenOcdHandler(str(fake_openocd), "x.cfg", workdir)
    h.open()
    process = h._process

    h.close()

    assert process.poll() is not None
    assert "shutdown" in (workdir / "commands.log").read_text()


def test_close_is_safe_when_never_opened(fake_openocd, workdir):
    OpenOcdHandler(str(fake_openocd), "x.cfg", workdir).close()


def test_resolve_openocd_prefers_explicit_env(monkeypatch, tmp_path):
    exe = tmp_path / "myopenocd"
    exe.write_text("")
    monkeypatch.setenv("ET_OPENOCD", str(exe))

    assert resolve_openocd() == str(exe)


def test_resolve_openocd_finds_energytrace_extension(monkeypatch, tmp_path):
    monkeypatch.delenv("ET_OPENOCD", raising=False)
    old = "ti-development-tools.energy-trace-tool-0.0.1"
    new = "ti-development-tools.energy-trace-tool-0.0.2"
    for ext in (old, new):
        exe = tmp_path / ext / "resources/openocd/linux-x64/openocd/bin/openocd"
        exe.parent.mkdir(parents=True)
        exe.write_text("")
    monkeypatch.setattr(handler_module, "EXTENSION_DIRS", [tmp_path])

    assert resolve_openocd() == str(
        tmp_path / new / "resources/openocd/linux-x64/openocd/bin/openocd"
    )


def test_resolve_openocd_falls_back_to_path(monkeypatch, tmp_path):
    monkeypatch.delenv("ET_OPENOCD", raising=False)
    monkeypatch.setattr(handler_module, "EXTENSION_DIRS", [tmp_path / "none"])
    exe = tmp_path / "bin" / "openocd"
    exe.parent.mkdir()
    exe.write_text("")
    exe.chmod(exe.stat().st_mode | stat.S_IEXEC)
    monkeypatch.setenv("PATH", str(exe.parent))

    assert resolve_openocd() == str(exe)


def test_resolve_openocd_raises_when_missing(monkeypatch, tmp_path):
    monkeypatch.delenv("ET_OPENOCD", raising=False)
    monkeypatch.setattr(handler_module, "EXTENSION_DIRS", [tmp_path / "none"])
    monkeypatch.setenv("PATH", "")

    with pytest.raises(OpenOcdError, match="ET_OPENOCD"):
        resolve_openocd()
