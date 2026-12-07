# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Minimal ELF32/ELF64 reader: section headers, section contents, notes, program headers.

Pure standard library. All offsets and sizes are bounds-checked against the file.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Dict, List, Optional

EM_NAMES = {
    3: "x86",
    8: "mips",
    40: "arm",
    62: "x86_64",
    183: "aarch64",
    243: "riscv",
}
EM_386 = 3
EM_ARM = 40
EM_X86_64 = 62
EM_AARCH64 = 183

SHT_NOBITS = 8
SHT_NOTE = 7
PT_LOAD = 1
PF_X = 1
NT_GNU_BUILD_ID = 3


class ElfError(ValueError):
    pass


@dataclass
class Section:
    name: str
    type: int
    flags: int
    addr: int
    offset: int
    size: int


@dataclass
class Segment:
    type: int
    flags: int
    offset: int
    vaddr: int
    filesz: int
    memsz: int


class ElfFile:
    def __init__(self, data: bytes, path: str = "<memory>"):
        self.data = data
        self.path = path
        if len(data) < 16 or data[:4] != b"\x7fELF":
            raise ElfError(f"{path}: not an ELF file")
        ei_class, ei_data = data[4], data[5]
        if ei_class not in (1, 2):
            raise ElfError(f"{path}: invalid ELF class {ei_class}")
        if ei_data not in (1, 2):
            raise ElfError(f"{path}: invalid ELF data encoding {ei_data}")
        self.is64 = ei_class == 2
        self.endian = "<" if ei_data == 1 else ">"
        e = self.endian
        if self.is64:
            fmt = e + "HHIQQQIHHHHHH"
        else:
            fmt = e + "HHIIIIIHHHHHH"
        need = 16 + struct.calcsize(fmt)
        if len(data) < need:
            raise ElfError(f"{path}: truncated ELF header")
        (
            self.e_type,
            self.e_machine,
            _version,
            self.e_entry,
            self.e_phoff,
            self.e_shoff,
            self.e_flags,
            _ehsize,
            self.e_phentsize,
            self.e_phnum,
            self.e_shentsize,
            self.e_shnum,
            self.e_shstrndx,
        ) = struct.unpack_from(fmt, data, 16)
        self.sections = self._read_sections()
        self.segments = self._read_segments()

    @classmethod
    def from_path(cls, path: str) -> "ElfFile":
        try:
            with open(path, "rb") as f:
                data = f.read()
        except OSError as exc:
            raise ElfError(f"{path}: cannot read: {exc.strerror}") from exc
        return cls(data, path)

    @property
    def machine_name(self) -> str:
        return EM_NAMES.get(self.e_machine, f"machine{self.e_machine}")

    def _check(self, off: int, size: int, what: str) -> None:
        if off < 0 or size < 0 or off + size > len(self.data):
            raise ElfError(
                f"{self.path}: {what} at offset {off} size {size} exceeds file "
                f"({len(self.data)} bytes): truncated"
            )

    def _read_sections(self) -> List[Section]:
        if self.e_shoff == 0 or self.e_shnum == 0:
            return []
        e = self.endian
        fmt = e + ("IIQQQQIIQQ" if self.is64 else "IIIIIIIIII")
        entsize = struct.calcsize(fmt)
        if self.e_shentsize < entsize:
            raise ElfError(f"{self.path}: invalid section header entry size")
        if self.e_shnum > 65535:
            raise ElfError(f"{self.path}: too many sections")
        self._check(self.e_shoff, self.e_shentsize * self.e_shnum, "section header table")
        raw = []
        for i in range(self.e_shnum):
            raw.append(struct.unpack_from(fmt, self.data, self.e_shoff + i * self.e_shentsize))
        names = b""
        if self.e_shstrndx < len(raw):
            s = raw[self.e_shstrndx]
            if s[1] != SHT_NOBITS:
                self._check(s[4], s[5], "section name table")
                names = self.data[s[4] : s[4] + s[5]]
        out = []
        for name_off, sh_type, flags, addr, offset, size, *_ in raw:
            name = ""
            if name_off < len(names):
                end = names.find(b"\x00", name_off)
                name = names[name_off : end if end >= 0 else len(names)].decode(
                    "utf-8", errors="replace"
                )
            out.append(Section(name, sh_type, flags, addr, offset, size))
        return out

    def _read_segments(self) -> List[Segment]:
        if self.e_phoff == 0 or self.e_phnum == 0:
            return []
        e = self.endian
        if self.is64:
            fmt = e + "IIQQQQQQ"
        else:
            fmt = e + "IIIIIIII"
        entsize = struct.calcsize(fmt)
        if self.e_phentsize < entsize:
            raise ElfError(f"{self.path}: invalid program header entry size")
        self._check(self.e_phoff, self.e_phentsize * self.e_phnum, "program header table")
        out = []
        for i in range(self.e_phnum):
            v = struct.unpack_from(fmt, self.data, self.e_phoff + i * self.e_phentsize)
            if self.is64:
                p_type, p_flags, off, vaddr, _paddr, filesz, memsz, _align = v
            else:
                p_type, off, vaddr, _paddr, filesz, memsz, p_flags, _align = v
            out.append(Segment(p_type, p_flags, off, vaddr, filesz, memsz))
        return out

    def section(self, name: str) -> Optional[Section]:
        for s in self.sections:
            if s.name == name:
                return s
        return None

    def section_data(self, sec: Section) -> bytes:
        if sec.type == SHT_NOBITS:
            raise ElfError(f"{self.path}: section {sec.name} has no file contents (NOBITS)")
        self._check(sec.offset, sec.size, f"section {sec.name}")
        return self.data[sec.offset : sec.offset + sec.size]

    def notes(self) -> List[Dict]:
        out = []
        for sec in self.sections:
            if sec.type != SHT_NOTE:
                continue
            data = self.section_data(sec)
            pos = 0
            e = self.endian
            while pos + 12 <= len(data):
                namesz, descsz, ntype = struct.unpack_from(e + "III", data, pos)
                pos += 12
                name_end = pos + namesz
                desc_off = pos + ((namesz + 3) & ~3)
                desc_end = desc_off + descsz
                if name_end > len(data) or desc_end > len(data):
                    raise ElfError(f"{self.path}: truncated note in {sec.name}")
                name = data[pos:name_end].rstrip(b"\x00").decode("ascii", errors="replace")
                out.append(
                    {
                        "section": sec.name,
                        "name": name,
                        "type": ntype,
                        "desc": data[desc_off:desc_end],
                    }
                )
                pos = desc_off + ((descsz + 3) & ~3)
        return out

    def build_id(self) -> Optional[bytes]:
        for note in self.notes():
            if note["name"] == "GNU" and note["type"] == NT_GNU_BUILD_ID:
                return note["desc"]
        return None

    def is_executable_address(self, addr: int) -> bool:
        for seg in self.segments:
            if seg.type == PT_LOAD and seg.flags & PF_X:
                if seg.vaddr <= addr < seg.vaddr + seg.memsz:
                    return True
        if not self.segments:
            for sec in self.sections:
                if sec.flags & 0x4 and sec.addr <= addr < sec.addr + sec.size:  # SHF_EXECINSTR
                    return True
        return False
