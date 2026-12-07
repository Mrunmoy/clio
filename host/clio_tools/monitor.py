# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Live serial monitor: framed binary records, plain text and Elysium-style crash dumps.

Byte stream segmentation: binary frames end at 0x00; text lines end at '\\n'. A line made only
of printable text is shown as soon as its newline arrives; anything else is held until the next
0x00 and decoded as a frame. If that frame fails, printable lines in front of it are shown as
text and only the remainder counts as a corrupted frame.
"""

from __future__ import annotations

import datetime as _dt
import time as _time
from typing import Callable, List, Optional

from . import crash as crashmod
from .dictionary import Dictionary
from .model import CaptureError, Entry, Session, SequenceTracker, TimeConverter, parse_session
from .render import render, text_line
from .wire import KIND_SESSION, StreamStats, WireError, decode_frame

_PRINTABLE = set(range(0x20, 0x7F)) | {0x09, 0x0D}


def host_time() -> str:
    now = _dt.datetime.now()
    return now.strftime("%H:%M:%S.") + f"{now.microsecond // 1000:03d}"


def _is_text(data: bytes) -> bool:
    return all(b in _PRINTABLE or b >= 0x80 for b in data)


class StreamMonitor:
    """Transport-independent decoder state. `out` receives display lines."""

    def __init__(self, out: Callable[[str], None], dictionary: Optional[Dictionary] = None,
                 symbolize: Optional[Callable] = None, host_timestamps: bool = True,
                 reorder_window: int = 64):
        self.out = out
        self.dictionary = dictionary
        self.symbolize = symbolize  # callable(CrashRecord) -> report text
        self.host_timestamps = host_timestamps
        self.stats = StreamStats()
        self._buf = bytearray()
        self._in_crash = False
        self._crash_lines: List[str] = []
        self.session: Optional[Session] = None
        self._sessions = 0
        self.tracker = SequenceTracker(-1, reorder_window)
        self.time = TimeConverter()
        self.records = 0
        self.crashes = 0
        self.max_buffer = 1 << 16

    def _emit(self, line: str) -> None:
        self.out(f"[{host_time()}] {line}" if self.host_timestamps else line)

    def feed(self, data: bytes) -> None:
        for byte in data:
            if byte == 0:
                self._end_frame()
            elif byte == 0x0A:
                self._buf.append(byte)
                line = bytes(self._buf[:-1])
                if _is_text(line):
                    self._buf.clear()
                    self._text_line(line.decode("utf-8", errors="replace").rstrip("\r"))
            else:
                self._buf.append(byte)
                if len(self._buf) > self.max_buffer:
                    self.stats.corrupted += 1
                    self._emit(f"<discarded {len(self._buf)} bytes without delimiter>")
                    self._buf.clear()

    def _end_frame(self) -> None:
        frame = bytes(self._buf)
        self._buf.clear()
        if not frame:
            return
        try:
            rec = decode_frame(frame, self.stats)
        except WireError as exc:
            nl = frame.rfind(b"\n")
            if nl >= 0 and _is_text(frame[:nl]):
                for line in frame[:nl].split(b"\n"):
                    self._text_line(line.decode("utf-8", errors="replace").rstrip("\r"))
                rest = frame[nl + 1 :]
                if rest:
                    try:
                        self._record(decode_frame(rest, self.stats))
                        return
                    except WireError as exc2:
                        exc = exc2
                else:
                    return
            self.stats.corrupted += 1
            self._emit(f"<corrupted frame: {exc}>")
            return
        self._record(rec)

    def _record(self, rec) -> None:
        self.stats.records += 1
        self.records += 1
        if rec.kind == KIND_SESSION:
            try:
                self.session = parse_session(rec, self._sessions, 0)
                self._sessions += 1
                self.tracker = SequenceTracker(self.session.index, self.tracker.window)
            except CaptureError as exc:
                self._emit(f"<malformed session record: {exc}>")
        before = self.tracker.missing
        self.tracker.push(rec.sequence)
        ext = self.time.extend(self.session, rec)
        entry = Entry(0, rec, self.session, ext)
        self._emit(text_line(entry, self.dictionary, render(entry, self.dictionary)))
        if self.tracker.missing > before:
            self._emit(f"<sequence gap: {self.tracker.missing - before} record(s) missing>")

    def _text_line(self, line: str) -> None:
        if crashmod.CRASH_BEGIN in line:
            self._in_crash = True
            self._crash_lines = []
            self._emit(line)
            return
        if crashmod.CRASH_END in line and self._in_crash:
            self._emit(line)
            self._in_crash = False
            self._process_crash(self._crash_lines)
            self._crash_lines = []
            return
        if self._in_crash:
            self._crash_lines.append(line)
        self._emit(line)

    def _process_crash(self, lines: List[str]) -> None:
        self.crashes += 1
        rec = crashmod.parse_text_dump(lines)
        if self.symbolize is None:
            report = crashmod.format_report(rec, None, None, ["no ELF given: not symbolicated"])
        else:
            report = self.symbolize(rec)
        for l in report.split("\n"):
            self.out(l)


def run_serial(port: str, baud: int, monitor: StreamMonitor, *, opener=None,
               sleep=_time.sleep, should_stop: Callable[[], bool] = lambda: False,
               reconnect_delay: float = 1.0, max_reconnects: Optional[int] = None) -> int:
    """Read from a serial port forever, reconnecting on disconnect.

    `opener(port, baud)` returns an object with read(n), in_waiting and close(); it defaults to
    pyserial. Exceptions from open/read that are OSError or serial.SerialException trigger a
    reconnect. Returns the number of reconnects performed.
    """
    serial_exc: tuple = (OSError,)
    if opener is None:
        try:
            import serial  # type: ignore
        except ImportError as exc:
            raise RuntimeError("pyserial is not installed (pip install pyserial)") from exc
        serial_exc = (OSError, serial.SerialException)

        def opener(p, b):  # noqa: E306
            return serial.Serial(p, b, timeout=0.1)
    else:
        try:
            import serial  # type: ignore
            serial_exc = (OSError, serial.SerialException)
        except ImportError:
            pass
    reconnects = 0
    while not should_stop():
        try:
            dev = opener(port, baud)
        except serial_exc as exc:
            monitor._emit(f"<cannot open {port}: {exc}; retrying>")
            reconnects += 1
            if max_reconnects is not None and reconnects > max_reconnects:
                return reconnects
            sleep(reconnect_delay)
            continue
        monitor._emit(f"<connected to {port} at {baud} baud>")
        try:
            while not should_stop():
                data = dev.read(getattr(dev, "in_waiting", 0) or 1)
                if data:
                    monitor.feed(data)
        except serial_exc as exc:
            monitor._emit(f"<serial disconnected: {exc}; reconnecting>")
            reconnects += 1
            if max_reconnects is not None and reconnects > max_reconnects:
                return reconnects
            sleep(reconnect_delay)
        finally:
            try:
                dev.close()
            except Exception:  # noqa: BLE001 - closing a dead port may raise anything
                pass
    return reconnects
