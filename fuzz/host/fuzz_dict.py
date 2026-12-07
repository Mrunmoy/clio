# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""ELF reader + clio_dict extraction, and the raw dictionary entry scanner."""

import sys

import atheris

import _common  # noqa: F401

with atheris.instrument_imports():
    from clio_tools.dictionary import DictionaryError, extract_from_elf, scan_entries
    from clio_tools.elf import ElfError, ElfFile


def TestOneInput(data: bytes) -> None:
    try:
        scan_entries(data)
    except DictionaryError:
        pass
    try:
        elf = ElfFile(data)
        extract_from_elf(elf, verify=bool(len(data) & 1))
    except (ElfError, DictionaryError):
        pass
    else:
        for s in elf.sections:
            try:
                elf.section_data(s)
            except ElfError:
                pass
        elf.is_executable_address(0x08000000)


if __name__ == "__main__":
    atheris.Setup(sys.argv, TestOneInput)
    atheris.Fuzz()
