# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

import contextlib
import logging
import os
import re
import shutil
import socket
import subprocess
import time
from pathlib import Path

logger = logging.getLogger(__name__)

EXTENSION_DIRS = [
    Path.home() / '.vscode-server' / 'extensions',
    Path.home() / '.vscode' / 'extensions',
]
EXTENSION_OPENOCD = 'resources/openocd/linux-x64/openocd/bin/openocd'

_PROMPT = b'> '
_TELNET_NEGOTIATION = re.compile(rb'\xff[\xfb-\xfe].')
_ERROR_LINE = re.compile(r'^(Error:.*|invalid command name.*)$', re.MULTILINE)


class OpenOcdError(Exception):
    """Raised for any failure to start or talk to OpenOCD."""


def resolve_openocd() -> str:
    """Locate an OpenOCD with 'xds110 et': $ET_OPENOCD, the EnergyTrace extension, then PATH."""
    explicit = os.environ.get('ET_OPENOCD')
    if explicit and Path(explicit).is_file():
        return explicit

    for extensions in EXTENSION_DIRS:
        pattern = f'ti-development-tools.energy-trace-tool-*/{EXTENSION_OPENOCD}'
        candidates = sorted(extensions.glob(pattern))
        if candidates:
            return str(candidates[-1])

    found = shutil.which('openocd')
    if found:
        return found

    raise OpenOcdError(
        'openocd not found. Set ET_OPENOCD, install the EnergyTrace VS Code extension, '
        'or add openocd to PATH.'
    )


class OpenOcdHandler:
    def __init__(
        self,
        openocd_path: str,
        config: str,
        workdir: Path,
        serial: str | None = None,
        startup_timeout: float = 15,
    ):
        """
        Starts OpenOCD and talks to it over its telnet port.

        :param openocd_path: The OpenOCD executable.
        :param config: The OpenOCD configuration file, for example 'board/ti_xds110et.cfg'.
        :param workdir: OpenOCD's working directory, where its output files are created.
        :param serial: The XDS110 serial number, or None to use the only connected probe.
        :param startup_timeout: Seconds to wait for OpenOCD to accept connections.
        """
        self.openocd_path = openocd_path
        self.config = config
        self.workdir = Path(workdir)
        self.serial = serial
        self.startup_timeout = startup_timeout
        self.host = '127.0.0.1'
        self.port = None
        self._process = None
        self._sock = None
        self._sent = None

    def open(self):
        """Starts OpenOCD and connects to its telnet port."""
        self.port = self._free_port()
        cmd = [self.openocd_path, '-f', self.config]
        if self.serial:
            cmd += ['-c', f'adapter serial {self.serial}']
        cmd += ['-c', 'reset_config srst_only', '-c', f'telnet_port {self.port}']

        logging.info(f"Starting {' '.join(cmd)} in {self.workdir}")
        with open(self.workdir / 'openocd.log', 'wb') as log:
            self._process = subprocess.Popen(
                cmd, cwd=self.workdir, stdout=log, stderr=subprocess.STDOUT
            )

        try:
            self._connect()
        except OpenOcdError as e:
            log_text = self._read_log()
            self.close()
            raise OpenOcdError(f'{e}\nopenocd log:\n{log_text}') from e

    def close(self):
        """Shuts OpenOCD down, which also releases the XDS110 for the next flash."""
        if self._sock:
            with contextlib.suppress(OpenOcdError, OSError):
                self.send_cmd('shutdown')
                self.receive_cmd(timeout=2)
            self._sock.close()
            self._sock = None

        if self._process:
            try:
                self._process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self._process.kill()
                self._process.wait()
            self._process = None

    def send_cmd(self, cmd: str):
        """Sends a command to OpenOCD."""
        if not self.is_open():
            raise OpenOcdError('Not connected to openocd')
        logging.debug(f'openocd> {cmd}')
        self._sock.sendall(cmd.encode() + b'\r\n')
        self._sent = cmd

    def receive_cmd(self, until: str | None = None, timeout: float = 10) -> str:
        """
        Reads the reply to the last command.

        Without 'until', reads up to the next prompt. With 'until', reads until the given
        regular expression appears. This is for the lines OpenOCD prints later and on its own,
        such as the end of a capture.

        :return: The received text, without the command echo and the prompt.
        """
        if until is None:
            text = self._read_until(lambda buf: buf.endswith(_PROMPT), timeout)
            text = text[: -len(_PROMPT)].decode(errors='replace')
        else:
            pattern = re.compile(until)
            text = self._read_until(
                lambda buf: bool(pattern.search(buf.decode(errors='replace'))), timeout
            ).decode(errors='replace')

        lines = text.replace('\r', '').split('\n')
        if lines and lines[0].strip() == self._sent:
            lines = lines[1:]
        reply = '\n'.join(lines).strip()

        error = _ERROR_LINE.search(reply)
        if error:
            raise OpenOcdError(f'openocd reported: {error.group(0)}')
        return reply

    def is_open(self) -> bool:
        """Checks if the connection is open."""
        return self._sock is not None

    def _connect(self):
        deadline = time.monotonic() + self.startup_timeout
        last_error = None
        while time.monotonic() < deadline:
            if self._process.poll() is not None:
                raise OpenOcdError('openocd exited before accepting connections')
            try:
                self._sock = socket.create_connection((self.host, self.port), timeout=1)
                self._read_until(lambda buf: buf.endswith(_PROMPT), deadline - time.monotonic())
                return
            except (OSError, OpenOcdError) as e:
                last_error = e
                if self._sock:
                    self._sock.close()
                    self._sock = None
                time.sleep(0.1)
        raise OpenOcdError(f'Could not connect to openocd telnet port {self.port}: {last_error}')

    def _read_until(self, is_done, timeout: float) -> bytes:
        deadline = time.monotonic() + timeout
        buf = b''
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise OpenOcdError(f'Timed out waiting for openocd reply: {buf[-200:]!r}')
            self._sock.settimeout(remaining)
            try:
                chunk = self._sock.recv(65536)
            except TimeoutError as e:
                raise OpenOcdError(f'Timed out waiting for openocd reply: {buf[-200:]!r}') from e
            if not chunk:
                raise OpenOcdError('openocd closed the telnet connection')
            buf += _TELNET_NEGOTIATION.sub(b'', chunk)
            if is_done(buf):
                return buf

    def _read_log(self) -> str:
        try:
            return (self.workdir / 'openocd.log').read_text(errors='replace')
        except OSError:
            return ''

    def _free_port(self) -> int:
        with socket.socket() as s:
            s.bind((self.host, 0))
            return s.getsockname()[1]
