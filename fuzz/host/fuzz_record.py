# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Record parser on unframed bytes, then rendering against a dictionary."""

import sys

import atheris

import _common  # noqa: F401

with atheris.instrument_imports():
    from clio_tools import wire
    from clio_tools.dictionary import Dictionary, Entry
    from clio_tools.encoder import Site
    from clio_tools.model import Entry as CapEntry
    from clio_tools.render import json_record, render, text_line

SITES = [Site(1, 2, "m", "a={} b={} c={}", "usi"), Site(2, 2, "m", "ev", "uB", fields="x,y"),
         Site(4, 2, "m", "tp", ""), Site(5, 2, "m", "metric", "", fields="ms"),
         Site(9, 2, "m", "prof", "")]
DICT = Dictionary({s.event_id: Entry(s.kind, s.level, s.event_id, s.module_id, len(s.signature),
                                     s.module, s.text, s.signature, s.fields.split(",") if s.fields else [])
                   for s in SITES})
IDS = [s.event_id for s in SITES]


def TestOneInput(data: bytes) -> None:
    if len(data) >= 12 and data[0] & 0x80:
        # steer some inputs onto known dictionary ids so rendering paths are reached
        data = data[:8] + IDS[data[1] % len(IDS)].to_bytes(4, "little") + data[12:]
        data = bytes([data[0] & 0x7F]) + data[1:]
    try:
        rec, _ = wire.parse_record(data, exact=False)
    except wire.WireError:
        return
    e = CapEntry(0, rec, None, rec.timestamp)
    r = render(e, DICT)
    text_line(e, DICT, r)
    json_record(e, DICT, r)


if __name__ == "__main__":
    atheris.Setup(sys.argv, TestOneInput)
    atheris.Fuzz()
