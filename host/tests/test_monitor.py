# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""`clio monitor` with a fake serial port."""

import pytest

from conftest import BUILD_ID, DOMAIN_US, LOG_LINK
from clio_tools import cli
from clio_tools.dictionary import Dictionary
from clio_tools.encoder import CaptureWriter
from clio_tools.monitor import StreamMonitor, run_serial
from test_crash import ELYSIUM_SAMPLE

serial = pytest.importorskip("serial")


class FakeSerial:
    """Serves scripted chunks; an Exception instance in the script is raised from read()."""

    def __init__(self, script):
        self.script = list(script)
        self.closed = False

    @property
    def in_waiting(self):
        return len(self.script[0]) if self.script and isinstance(self.script[0], bytes) else 0

    def read(self, n):
        if not self.script:
            return b""
        item = self.script.pop(0)
        if isinstance(item, BaseException):
            raise item
        return item

    def close(self):
        self.closed = True


def frames():
    w = CaptureWriter(capture_header=False)
    w.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    w.emit(LOG_LINK, 1, "a", timestamp=1)
    w.skip(2)
    w.emit(LOG_LINK, 2, "b", timestamp=2)
    return w.frames


def make_monitor(fw):
    lines = []
    d = Dictionary.load(str(fw[1]))
    return StreamMonitor(lines.append, d, host_timestamps=False, reorder_window=0), lines


def test_mixed_text_frames_and_crash_dump(fw):
    mon, lines = make_monitor(fw)
    f = frames()
    stream = (b"boot banner\r\n" + f[0] + f[1] + b"plain text line\n" + f[2] +
              ELYSIUM_SAMPLE.replace("\n", "\r\n").encode() + b"after crash\n")
    for i in range(0, len(stream), 7):  # arbitrary chunking
        mon.feed(stream[i : i + 7])
    text = "\n".join(lines)
    assert lines[0] == "boot banner"
    assert "session format=1" in lines[1]
    assert "link up speed=1 duplex=a" in lines[2]
    assert "plain text line" in lines[3]
    assert "link up speed=2 duplex=b" in lines[4]
    assert "<sequence gap: 2 record(s) missing>" in lines[5]
    assert "=== CRASH DUMP BEGIN ===" in text and "Crash (text): HardFault" in text
    assert "PRECISERR" in text and "not symbolicated" in text
    assert lines[-1] == "after crash"
    assert mon.records == 3 and mon.crashes == 1 and mon.stats.corrupted == 0


def test_text_glued_to_frame_without_newline_flush(fw):
    mon, lines = make_monitor(fw)
    f = frames()
    # a text line whose newline arrives right before frame bytes, all before one delimiter
    mon.feed(b"\x01\x02partial")  # binary junk + text, no newline: held
    mon.feed(b"\x00")
    mon.feed(b"hello\n" + f[0])
    assert any("corrupted frame" in l for l in lines)
    assert "hello" in lines and any("session" in l for l in lines)


def test_corrupted_frame_reported(fw):
    mon, lines = make_monitor(fw)
    bad = bytearray(frames()[1])
    bad[3] ^= 0xFF
    mon.feed(bytes(bad))
    assert lines[-1].startswith("<corrupted frame:")


def test_reconnect_after_disconnect(fw):
    mon, lines = make_monitor(fw)
    f = frames()
    ports = [
        FakeSerial([f[0], serial.SerialException("device reports readiness but returned no data")]),
        serial.SerialException("could not open port"),
        FakeSerial([f[1], f[2]]),
    ]
    opened = []

    def opener(port, baud):
        item = ports.pop(0)
        if isinstance(item, Exception):
            raise item
        opened.append(item)
        return item

    sleeps = []
    reconnects = run_serial("/dev/fake", 115200, mon, opener=opener, sleep=sleeps.append,
                            should_stop=lambda: not ports and not opened[-1].script)
    assert reconnects == 2 and len(sleeps) == 2
    assert all(p.closed for p in opened[:1])
    text = "\n".join(lines)
    assert "<serial disconnected:" in text and "<cannot open /dev/fake" in text
    assert text.count("<connected to /dev/fake") == 2
    assert "link up speed=1" in text and "link up speed=2" in text


def test_max_reconnects_bounds_loop(fw):
    mon, lines = make_monitor(fw)

    def opener(port, baud):
        raise OSError("no such device")

    assert run_serial("/dev/none", 9600, mon, opener=opener, sleep=lambda s: None,
                      max_reconnects=3) == 4


def test_crash_symbolizer_hook_called(fw):
    seen = []
    mon = StreamMonitor(lambda l: None, None, symbolize=lambda rec: seen.append(rec) or "report",
                        host_timestamps=True)
    mon.feed(ELYSIUM_SAMPLE.encode())
    assert len(seen) == 1 and seen[0].pc == 0x08000ABC


def test_cli_monitor_uses_pyserial(monkeypatch, fw, capsys):
    f = frames()
    port = FakeSerial([f[0], f[1], KeyboardInterrupt()])
    monkeypatch.setattr(serial, "Serial", lambda p, b, timeout: port)
    rc = cli.main(["monitor", "--port", "/dev/ttyFAKE", "-d", str(fw[1]), "--no-host-time"])
    out = capsys.readouterr().out
    assert rc == 0 and "link up speed=1 duplex=a" in out


def test_cli_monitor_with_elf_decodes_crash_dump(monkeypatch, fw, capsys):
    port = FakeSerial([ELYSIUM_SAMPLE.encode(), KeyboardInterrupt()])
    monkeypatch.setattr(serial, "Serial", lambda p, b, timeout: port)
    rc = cli.main(["monitor", "--port", "/dev/ttyFAKE", "--elf", str(fw[0]), "--no-host-time"])
    out = capsys.readouterr().out
    assert rc == 0 and "Crash (text): HardFault" in out
    assert "Symbolicated (verified registers):" in out and "HEURISTIC" in out


def test_cli_monitor_missing_symbolizer_degrades(monkeypatch, fw, capsys):
    port = FakeSerial([ELYSIUM_SAMPLE.encode(), KeyboardInterrupt()])
    monkeypatch.setattr(serial, "Serial", lambda p, b, timeout: port)
    rc = cli.main(["monitor", "--port", "/dev/ttyFAKE", "--elf", str(fw[0]), "--no-host-time",
                   "--toolchain-prefix", "nonexistent-", "--symbolizer", "addr2line"])
    captured = capsys.readouterr()
    assert rc == 0 and "will not be symbolicated" in captured.err
    assert "Crash (text): HardFault" in captured.out and "<not symbolicated>" in captured.out
