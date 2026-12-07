# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Capture writer for tests and fixtures. Not used by the decoding commands."""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Iterable, List, Optional, Sequence, Tuple

from . import identity
from .dictionary import encode_entry
from .wire import (
    CAPTURE_MAGIC,
    KIND_LOSS,
    KIND_METRIC,
    KIND_PROFILE,
    KIND_SESSION,
    KIND_TRACE,
    crc32,
    encode_frame,
    encode_record,
)


@dataclass
class Site:
    kind: int
    level: int
    module: str
    text: str
    signature: str = ""
    fields: str = ""
    file: str = "main.cpp"
    line: int = 1

    @property
    def event_id(self) -> int:
        return identity.event_id(self.kind, self.level, self.module, self.text, self.signature)

    @property
    def module_id(self) -> int:
        return identity.module_id(self.module)

    def dict_entry(self) -> bytes:
        return encode_entry(
            self.kind, self.level, self.module, self.text, self.signature,
            file=self.file, line=self.line, fields=self.fields,
        )


@dataclass
class Domain:
    id: int = 0
    kind: int = 1
    sync: int = 3
    counter_bits: int = 64
    frequency_hz: int = 1_000_000
    uncertainty_ns: int = 0xFFFFFFFF


class CaptureWriter:
    """Builds a capture. Each emit assigns the next sequence number unless one is given."""

    def __init__(self, capture_header: bool = True):
        self.frames: List[bytes] = []
        self.records: List[bytes] = []
        self.sequence = 0
        self.capture_header = capture_header

    def _next(self, sequence: Optional[int]) -> int:
        if sequence is None:
            sequence = self.sequence
        self.sequence = (sequence + 1) & 0xFFFFFFFF
        return sequence

    def raw(self, record: bytes) -> "CaptureWriter":
        self.records.append(record)
        self.frames.append(encode_frame(record))
        return self

    def record(self, kind: int, *, sequence: Optional[int] = None, **kw) -> "CaptureWriter":
        return self.raw(encode_record(kind, sequence=self._next(sequence), **kw))

    def session(self, build_id: bytes = b"", boot_id: int = 1,
                domains: Sequence[Domain] = (Domain(),), format_version: int = 1,
                **kw) -> "CaptureWriter":
        args = [("u", format_version), ("B", build_id), ("u", boot_id)]
        for d in domains:
            args += [("u", d.id), ("u", d.kind), ("u", d.sync), ("u", d.counter_bits),
                     ("u", d.frequency_hz), ("u", d.uncertainty_ns)]
        return self.record(KIND_SESSION, level=2, args=args, **kw)

    def emit(self, site: Site, *values, **kw) -> "CaptureWriter":
        if not kw.get("truncated") and len(values) != len(site.signature):
            raise ValueError("value count does not match signature")
        args = list(zip(site.signature, values))
        return self.record(site.kind, level=site.level, module=site.module_id,
                           event_id=site.event_id, args=args, **kw)

    def trace(self, site: Site, op: int, *args: Tuple[str, object], **kw) -> "CaptureWriter":
        return self.record(KIND_TRACE, level=site.level, module=site.module_id,
                           event_id=site.event_id, args=[("u", op)] + list(args), **kw)

    def loss(self, counters: Iterable[Tuple[int, int]], **kw) -> "CaptureWriter":
        args = []
        for cid, val in counters:
            args += [("u", cid), ("u", val)]
        return self.record(KIND_LOSS, level=4, args=args, **kw)

    def metric(self, site: Site, mtype: int, *args: Tuple[str, object], **kw) -> "CaptureWriter":
        return self.record(KIND_METRIC, level=site.level, module=site.module_id,
                           event_id=site.event_id, args=[("u", mtype)] + list(args), **kw)

    def histogram(self, site: Site, count: int, total: int,
                  buckets: Sequence[Tuple[int, int]], **kw) -> "CaptureWriter":
        args = [("u", count), ("i", total), ("u", len(buckets))]
        for bound, c in buckets:
            args += [("i", bound), ("u", c)]
        return self.metric(site, 4, *args, **kw)

    def profile(self, site: Site, scope: int, calls: int, incl: int, excl: int, mx: int,
                **kw) -> "CaptureWriter":
        return self.record(KIND_PROFILE, level=site.level, module=site.module_id,
                           event_id=site.event_id,
                           args=[("u", scope), ("u", calls), ("u", incl), ("u", excl), ("u", mx)],
                           **kw)

    def skip(self, n: int = 1) -> "CaptureWriter":
        """Simulate n records lost after sequence assignment."""
        self.sequence = (self.sequence + n) & 0xFFFFFFFF
        return self

    def bytes(self) -> bytes:
        body = b"".join(self.frames)
        return (CAPTURE_MAGIC + body) if self.capture_header else body


def dictionary_blob(sites: Iterable[Site], align: int = 4) -> bytes:
    """Section contents for `clio_dict`: entries padded to `align` with zeros."""
    out = bytearray()
    for s in sites:
        out += s.dict_entry()
        while len(out) % align:
            out.append(0)
    return bytes(out)


# --- minimal ELF writer (fixtures and fuzz seeds; not a linker) --------------------------------


def build_elf(sections: Sequence[Tuple[str, int, bytes]], *, is64: bool = False, machine: int = 40,
              build_id: Optional[bytes] = None, text_addr: int = 0x08000000,
              text_size: int = 0x1000) -> bytes:
    """Build a little-endian ELF with the given (name, sh_type, data) sections.

    Adds .note.gnu.build-id when build_id is given and one PT_LOAD R+X segment covering
    [text_addr, text_addr + text_size).
    """
    secs = list(sections)
    if build_id is not None:
        note = struct.pack("<III", 4, len(build_id), 3) + b"GNU\x00" + build_id
        while len(note) % 4:
            note += b"\x00"
        secs.append((".note.gnu.build-id", 7, note))
    names = bytearray(b"\x00")
    name_offs = []
    for name, _, _ in secs:
        name_offs.append(len(names))
        names += name.encode() + b"\x00"
    shstr_off = len(names)
    names += b".shstrtab\x00"

    ehsize = 64 if is64 else 52
    phentsize = 56 if is64 else 32
    shentsize = 64 if is64 else 40
    data = bytearray(ehsize + phentsize)
    offsets = []
    for _, _, content in secs:
        while len(data) % 4:
            data.append(0)
        offsets.append(len(data))
        data += content
    shstr_file_off = len(data)
    data += names
    while len(data) % 8:
        data.append(0)
    shoff = len(data)
    shdrs = [(0, 0, 0, 0, 0, 0)]
    for (name, typ, content), noff, off in zip(secs, name_offs, offsets):
        flags = 0x2 if typ != 8 else 0x3
        shdrs.append((noff, typ, flags, 0, off, len(content)))
    shdrs.append((shstr_off, 3, 0, 0, shstr_file_off, len(names)))
    for noff, typ, flags, addr, off, size in shdrs:
        if is64:
            data += struct.pack("<IIQQQQIIQQ", noff, typ, flags, addr, off, size, 0, 0, 1, 0)
        else:
            data += struct.pack("<IIIIIIIIII", noff, typ, flags, addr, off, size, 0, 0, 1, 0)
    ident = b"\x7fELF" + bytes([2 if is64 else 1, 1, 1]) + bytes(9)
    if is64:
        hdr = struct.pack("<HHIQQQIHHHHHH", 2, machine, 1, text_addr, ehsize, shoff, 0, ehsize,
                          phentsize, 1, shentsize, len(shdrs), len(shdrs) - 1)
        ph = struct.pack("<IIQQQQQQ", 1, 5, 0, text_addr, text_addr, 0, text_size, 4)
    else:
        hdr = struct.pack("<HHIIIIIHHHHHH", 2, machine, 1, text_addr, ehsize, shoff, 0, ehsize,
                          phentsize, 1, shentsize, len(shdrs), len(shdrs) - 1)
        ph = struct.pack("<IIIIIIII", 1, 0, text_addr, text_addr, 0, text_size, 5, 4)
    data[0:ehsize] = ident + hdr
    data[ehsize : ehsize + phentsize] = ph
    return bytes(data)


# --- crash records (docs/CRASH_FORMAT.md base layout) ------------------------------------------


def crash_record(arch: int, fault_kind: int, flags: int = 0, *, core: int = 0, sequence: int = 0,
                 tlvs: Sequence[Tuple[int, bytes]] = ()) -> bytes:
    body = b"".join(struct.pack("<BH", t, len(v)) + v for t, v in tlvs)
    total = 16 + len(body) + 4
    head = b"CLCR" + struct.pack("<BBBBHBBI", 1, arch, fault_kind, flags, total, core, 0, sequence)
    rec = head + body
    return rec + struct.pack("<I", crc32(rec))


def tlv_registers(regs: Sequence[Tuple[int, int]]) -> Tuple[int, bytes]:
    return 1, b"".join(struct.pack("<BQ", r, v) for r, v in regs)


def tlv_fault_status(regs: Sequence[Tuple[int, int]]) -> Tuple[int, bytes]:
    return 2, b"".join(struct.pack("<BI", r, v) for r, v in regs)


def tlv_stack(start: int, words: Sequence[int], width: int = 4) -> Tuple[int, bytes]:
    fmt = "<I" if width == 4 else "<Q"
    return 7, struct.pack("<Q", start) + b"".join(struct.pack(fmt, w) for w in words)
