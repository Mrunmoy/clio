# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Frame decoder + capture pipeline. Invariant: every yielded record passed its CRC check."""

import struct
import sys
import zlib

import atheris

import _common  # noqa: F401

with atheris.instrument_imports():
    from clio_tools import wire
    from clio_tools.analyse import analyse
    from clio_tools.model import CaptureError, load_capture
    from clio_tools.render import render
    from clio_tools.trace_export import to_chrome


def TestOneInput(data: bytes) -> None:
    dec = wire.FrameDecoder(max_frame=4096)
    half = len(data) // 2
    items = list(dec.feed(data[:half])) + list(dec.feed(data[half:]))
    dec.finish()
    for item in items:
        if item.record is not None:
            payload = wire.cobs_decode(item.raw)
            crc = struct.unpack("<I", payload[-4:])[0]
            if zlib.crc32(payload[:-4]) != crc:
                raise AssertionError("record yielded with failing CRC")
    if dec.stats.records + dec.stats.corrupted != dec.stats.frames:
        raise AssertionError("frame accounting mismatch")
    try:
        cap = load_capture(data, reorder_window=4)
    except CaptureError:
        return
    for e in cap.entries:
        render(e, None)
    analyse(cap, None)
    to_chrome(cap, None)


if __name__ == "__main__":
    atheris.Setup(sys.argv, TestOneInput)
    atheris.Fuzz()
