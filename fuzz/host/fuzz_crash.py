# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Crash record (binary TLV) and Elysium text dump parsers."""

import sys

import atheris

import _common  # noqa: F401

with atheris.instrument_imports():
    from clio_tools import crash
    from clio_tools.elf import ElfFile
    from clio_tools.encoder import build_elf

ELF = ElfFile(build_elf([("clio_dict", 1, b"")], text_addr=0x08000000, text_size=0x10000))


def TestOneInput(data: bytes) -> None:
    recs, _ = crash.load_crashes(data)
    for r in recs:
        crash.format_report(r, {}, ELF, [])
        crash.all_lookup_addresses(r, ELF)
    if data[:1] == b"T":
        text = data[1:].decode("utf-8", errors="replace")
        for lines in crash.split_text_dumps(crash.CRASH_BEGIN + "\n" + text):
            crash.format_report(crash.parse_text_dump(lines), None, None, [])


if __name__ == "__main__":
    atheris.Setup(sys.argv, TestOneInput)
    atheris.Fuzz()
