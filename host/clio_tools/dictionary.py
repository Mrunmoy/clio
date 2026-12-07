# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Dictionary extraction (ELF section `clio_dict`) and the JSON dictionary file."""

from __future__ import annotations

import json
import struct
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from . import identity
from .elf import ElfError, ElfFile
from .wire import CHAR_TO_TAG, KIND_NAMES, level_name

DICT_MAGIC = b"CLD1"
DICT_SECTION = "clio_dict"
ENTRY_FIXED = 17
JSON_FORMAT = "clio-dictionary"
JSON_VERSION = 1


class DictionaryError(ValueError):
    pass


@dataclass
class Entry:
    kind: int
    level: int
    event_id: int
    module_id: int
    argc: int
    module: str
    text: str
    signature: str
    fields: List[str]
    locations: List[Tuple[str, int]] = field(default_factory=list)

    def identity_key(self):
        return (self.kind, self.level, self.module, self.text, self.signature)

    def site(self) -> str:
        if not self.locations:
            return "<no location>"
        f, line = self.locations[0]
        return f"{f or '<unknown file>'}:{line}"

    def describe(self) -> str:
        return (
            f"kind={KIND_NAMES.get(self.kind, self.kind)} level={level_name(self.level)} "
            f"module={self.module!r} text={self.text!r} signature={self.signature!r} "
            f"at {', '.join(f'{f}:{l}' for f, l in self.locations) or '<no location>'}"
        )

    def to_json(self) -> dict:
        return {
            "id": self.event_id,
            "id_hex": f"0x{self.event_id:08x}",
            "kind": self.kind,
            "kind_name": KIND_NAMES.get(self.kind, str(self.kind)),
            "level": self.level,
            "level_name": level_name(self.level),
            "module": self.module,
            "module_id": self.module_id,
            "text": self.text,
            "signature": self.signature,
            "fields": self.fields,
            "locations": [{"file": f, "line": l} for f, l in self.locations],
        }

    @classmethod
    def from_json(cls, d: dict) -> "Entry":
        sig = d.get("signature", "")
        return cls(
            kind=int(d["kind"]),
            level=int(d["level"]),
            event_id=int(d["id"]),
            module_id=int(d.get("module_id", identity.module_id(d["module"]))),
            argc=len(sig),
            module=d["module"],
            text=d["text"],
            signature=sig,
            fields=list(d.get("fields", [])),
            locations=[(l.get("file", ""), int(l.get("line", 0))) for l in d.get("locations", [])],
        )


def _cstr(data: bytes, pos: int, end: int, what: str, at: int) -> Tuple[str, int]:
    nul = data.find(b"\x00", pos, end)
    if nul < 0:
        raise DictionaryError(f"dictionary entry at offset {at}: unterminated {what} string")
    return data[pos:nul].decode("utf-8", errors="replace"), nul + 1


def parse_entry(data: bytes, pos: int) -> Tuple[Entry, int]:
    """Parse one CLD1 entry at data[pos]. Returns (entry, next position)."""
    if pos + ENTRY_FIXED > len(data):
        raise DictionaryError(f"dictionary entry at offset {pos}: truncated header")
    if data[pos : pos + 4] != DICT_MAGIC:
        raise DictionaryError(f"dictionary entry at offset {pos}: bad magic")
    (length,) = struct.unpack_from("<H", data, pos + 4)
    if length < ENTRY_FIXED:
        raise DictionaryError(f"dictionary entry at offset {pos}: length {length} too small")
    end = pos + length
    if end > len(data):
        raise DictionaryError(
            f"dictionary entry at offset {pos}: length {length} exceeds section "
            f"({len(data) - pos} bytes left): truncated section"
        )
    kind, level, eid, mid, line, argc = struct.unpack_from("<BBIHHB", data, pos + 6)
    p = pos + ENTRY_FIXED
    module, p = _cstr(data, p, end, "module", pos)
    text, p = _cstr(data, p, end, "text", pos)
    fname, p = _cstr(data, p, end, "file", pos)
    sig, p = _cstr(data, p, end, "signature", pos)
    fields_s, p = _cstr(data, p, end, "field names", pos)
    if len(sig) != argc:
        raise DictionaryError(
            f"dictionary entry at offset {pos}: signature {sig!r} has {len(sig)} chars, argc={argc}"
        )
    bad = [c for c in sig if c not in CHAR_TO_TAG]
    if bad:
        raise DictionaryError(f"dictionary entry at offset {pos}: invalid signature chars {bad}")
    fields = [f.strip() for f in fields_s.split(",")] if fields_s else []
    entry = Entry(kind, level, eid, mid, argc, module, text, sig, fields, [(fname, line)])
    return entry, end


def scan_entries(data: bytes) -> List[Entry]:
    """Scan a section for entries; bytes between entries are padding."""
    out = []
    pos = 0
    while True:
        idx = data.find(DICT_MAGIC, pos)
        if idx < 0:
            break
        entry, pos = parse_entry(data, idx)
        out.append(entry)
    return out


def verify_entry(e: Entry) -> None:
    mid = identity.module_id(e.module)
    if mid != e.module_id:
        raise DictionaryError(
            f"module id mismatch for {e.module!r} at {e.site()}: entry has 0x{e.module_id:04x}, "
            f"FNV-1a gives 0x{mid:04x}"
        )
    eid = identity.event_id(e.kind, e.level, e.module, e.text, e.signature)
    if eid != e.event_id:
        raise DictionaryError(
            f"event id mismatch at {e.site()} ({e.text!r}): entry has 0x{e.event_id:08x}, "
            f"FNV-1a gives 0x{eid:08x}"
        )


def merge_entries(entries: List[Entry]) -> Tuple[List[Entry], List[str]]:
    """Dedupe identical identities (merging locations); raise on id collisions."""
    by_id: Dict[int, Entry] = {}
    warnings = []
    for e in entries:
        prev = by_id.get(e.event_id)
        if prev is None:
            by_id[e.event_id] = Entry(**{**e.__dict__, "locations": list(e.locations)})
            continue
        if prev.identity_key() != e.identity_key():
            raise DictionaryError(
                f"identity collision on event id 0x{e.event_id:08x}:\n"
                f"  site 1: {prev.describe()}\n  site 2: {e.describe()}"
            )
        if prev.fields != e.fields:
            warnings.append(
                f"event 0x{e.event_id:08x}: field names differ between sites "
                f"({prev.fields} vs {e.fields}); keeping the first"
            )
        for loc in e.locations:
            if loc not in prev.locations:
                prev.locations.append(loc)
    merged = sorted(by_id.values(), key=lambda x: x.event_id)
    for e in merged:
        e.locations.sort()
    return merged, warnings


@dataclass
class Dictionary:
    entries: Dict[int, Entry]
    build_id: Optional[bytes] = None
    source: Optional[str] = None
    machine: Optional[str] = None
    warnings: List[str] = field(default_factory=list)

    def get(self, event_id: int) -> Optional[Entry]:
        return self.entries.get(event_id)

    def module_name(self, mid: int) -> Optional[str]:
        for e in self.entries.values():
            if e.module_id == mid:
                return e.module
        return None

    def to_json(self) -> dict:
        return {
            "format": JSON_FORMAT,
            "version": JSON_VERSION,
            "source": self.source,
            "machine": self.machine,
            "build_id": self.build_id.hex() if self.build_id is not None else None,
            "entries": [e.to_json() for e in sorted(self.entries.values(), key=lambda x: x.event_id)],
        }

    def save(self, path: str) -> None:
        with open(path, "w", encoding="utf-8") as f:
            json.dump(self.to_json(), f, indent=2, sort_keys=False)
            f.write("\n")

    @classmethod
    def load(cls, path: str) -> "Dictionary":
        try:
            with open(path, "r", encoding="utf-8") as f:
                d = json.load(f)
        except OSError as exc:
            raise DictionaryError(f"{path}: cannot read: {exc.strerror}") from exc
        except (json.JSONDecodeError, UnicodeDecodeError) as exc:
            raise DictionaryError(f"{path}: not a JSON dictionary: {exc}") from exc
        if not isinstance(d, dict) or d.get("format") != JSON_FORMAT:
            raise DictionaryError(f"{path}: not a Clio dictionary (missing format marker)")
        if d.get("version") != JSON_VERSION:
            raise DictionaryError(f"{path}: unsupported dictionary version {d.get('version')}")
        try:
            entries = [Entry.from_json(e) for e in d.get("entries", [])]
        except (KeyError, TypeError, ValueError) as exc:
            raise DictionaryError(f"{path}: malformed dictionary entry: {exc}") from exc
        bid = d.get("build_id")
        try:
            build_id = bytes.fromhex(bid) if bid else None
        except ValueError as exc:
            raise DictionaryError(f"{path}: malformed build_id") from exc
        return cls({e.event_id: e for e in entries}, build_id, d.get("source"), d.get("machine"))


def extract_from_elf(elf: ElfFile, verify: bool = True) -> Dictionary:
    sec = elf.section(DICT_SECTION)
    if sec is None:
        raise DictionaryError(f"{elf.path}: no {DICT_SECTION} section (built without Clio "
                              "dictionary entries, or stripped)")
    try:
        data = elf.section_data(sec)
    except ElfError as exc:
        raise DictionaryError(str(exc)) from exc
    raw = scan_entries(data)
    if verify:
        for e in raw:
            verify_entry(e)
    merged, warnings = merge_entries(raw)
    try:
        bid = elf.build_id()
    except ElfError as exc:
        raise DictionaryError(str(exc)) from exc
    return Dictionary(
        {e.event_id: e for e in merged}, bid, elf.path, elf.machine_name, warnings
    )


def encode_entry(
    kind: int,
    level: int,
    module: str,
    text: str,
    signature: str = "",
    *,
    file: str = "",
    line: int = 0,
    fields: str = "",
    event_id: Optional[int] = None,
    module_id_value: Optional[int] = None,
) -> bytes:
    eid = identity.event_id(kind, level, module, text, signature) if event_id is None else event_id
    mid = identity.module_id(module) if module_id_value is None else module_id_value
    strings = b"".join(s.encode("utf-8") + b"\x00" for s in (module, text, file, signature, fields))
    length = ENTRY_FIXED + len(strings)
    return (
        DICT_MAGIC
        + struct.pack("<HBBIHHB", length, kind, level, eid, mid, min(line, 65535), len(signature))
        + strings
    )
