# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Flight-recorder retained-RAM image parser and inspector.

Matches the binary layout in src/flight_recorder/layout.hpp and decode.cpp.
Pure standard library.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from .dictionary import Dictionary
from .model import ClockDomain, Entry, Session, TimeConverter
from .render import json_record, render, text_line
from .wire import WireError, crc32, level_name, parse_record

FLIGHT_MAGIC = 0x52464C43  # "CLFR" little-endian
LAYOUT_VERSION = 1
HEADER_COPY_SIZE = 96
PRIMARY_HEADER_OFFSET = 0
BACKUP_HEADER_OFFSET = 96
CONTROL_OFFSET = 192
DATA_OFFSET = 240
RECORD_HEADER_SIZE = 16
MAX_BUILD_ID = 32
MAX_CAPACITY = ((1 << 24) - 1) * 4

STATE_RESERVED = 0x52  # 'R'
STATE_COMMITTED = 0x43  # 'C'
STATE_ABORTED = 0x41  # 'A'

STATE_NAMES = {
    STATE_RESERVED: "reserved",
    STATE_COMMITTED: "committed",
    STATE_ABORTED: "aborted",
}

POLICY_NAMES = {
    0: "overwrite_oldest",
    1: "drop_newest",
}

TRIGGER_REASON_NAMES = {
    0: "none",
    1: "severity",
    2: "application",
    3: "fault",
    4: "recovered",
    5: "manual",
}

_HEAD_FROZEN = 1 << 31
_HEAD_INFLIGHT_SHIFT = 24
_HEAD_INFLIGHT_MASK = 0x7F << 24
_HEAD_OFFSET_MASK = 0x00FFFFFF


class FlightError(ValueError):
    """Malformed or unformatted flight-recorder image."""


def record_footprint(length: int) -> int:
    return (RECORD_HEADER_SIZE + length + 3) & ~3


@dataclass
class HeaderCopyStatus:
    state: str  # "valid", "invalid", "absent"
    reason: Optional[str] = None
    crc_stored: Optional[int] = None
    crc_computed: Optional[int] = None

    def to_json(self) -> dict:
        out: dict = {"state": self.state}
        if self.reason is not None:
            out["reason"] = self.reason
        if self.crc_stored is not None:
            out["crc_stored"] = self.crc_stored
        if self.crc_computed is not None:
            out["crc_computed"] = self.crc_computed
        return out


@dataclass
class FlightHeader:
    version: int
    copy_size: int
    capacity: int
    nonce: int
    boot_id: int
    policy: int
    trigger_level: int
    build_id: bytes
    clock: ClockDomain
    post_trigger_records: int
    crc: int

    @property
    def policy_name(self) -> str:
        return POLICY_NAMES.get(self.policy, f"policy{self.policy}")

    def to_json(self) -> dict:
        return {
            "magic": "CLFR",
            "version": self.version,
            "copy_size": self.copy_size,
            "capacity": self.capacity,
            "nonce": self.nonce,
            "boot_id": self.boot_id,
            "policy": self.policy_name,
            "trigger_level": self.trigger_level,
            "trigger_level_name": "off" if self.trigger_level == 0xFF else level_name(self.trigger_level),
            "post_trigger_records": self.post_trigger_records,
            "build_id": self.build_id.hex() if self.build_id else None,
            "clock": self.clock.to_json(),
            "crc": self.crc,
        }


@dataclass
class ControlStats:
    frozen: bool
    in_flight: int
    head_offset: int
    reason: int
    freeze_cause: int
    trigger_level: int
    trigger_sequence: int
    trigger_code: int
    post_remaining: int
    triggers: int
    committed: int
    dropped: int
    failed_commits: int
    next_sequence: int
    freeze_sequence: int

    def to_json(self) -> dict:
        return {
            "frozen": self.frozen,
            "in_flight": self.in_flight,
            "head_offset": self.head_offset,
            "trigger_reason": TRIGGER_REASON_NAMES.get(self.reason, f"reason{self.reason}"),
            "freeze_cause": TRIGGER_REASON_NAMES.get(self.freeze_cause, f"reason{self.freeze_cause}"),
            "trigger_level": self.trigger_level,
            "trigger_sequence": self.trigger_sequence,
            "trigger_code": self.trigger_code,
            "post_remaining": self.post_remaining,
            "triggers": self.triggers,
            "committed": self.committed,
            "dropped": self.dropped,
            "failed_commits": self.failed_commits,
            "next_sequence": self.next_sequence,
            "freeze_sequence": self.freeze_sequence,
        }


@dataclass
class FlightRecord:
    offset: int  # offset inside data area
    sequence: int
    length: int
    crc: int
    payload: bytes


@dataclass
class FlightAnomaly:
    offset: int
    sequence: int
    length: int
    kind: str  # "reserved", "aborted", "corrupt"
    detail: str

    def to_json(self) -> dict:
        return {
            "offset": self.offset,
            "sequence": self.sequence,
            "length": self.length,
            "kind": self.kind,
            "detail": self.detail,
        }


@dataclass
class FlightImage:
    region_size: int
    header: FlightHeader
    primary_status: HeaderCopyStatus
    backup_status: HeaderCopyStatus
    header_repaired: bool
    control: ControlStats
    records: List[FlightRecord] = field(default_factory=list)
    anomalies: List[FlightAnomaly] = field(default_factory=list)
    uncommitted: int = 0
    corrupt: int = 0


def _check_header_copy(data: bytes, offset: int) -> Tuple[HeaderCopyStatus, Optional[FlightHeader]]:
    h = data[offset : offset + HEADER_COPY_SIZE]
    (magic,) = struct.unpack_from("<I", h, 0)
    if magic != FLIGHT_MAGIC:
        return HeaderCopyStatus("absent", f"magic 0x{magic:08x} != 0x{FLIGHT_MAGIC:08x}"), None
    (stored_crc,) = struct.unpack_from("<I", h, 92)
    computed_crc = crc32(h[:92])
    if stored_crc != computed_crc:
        return HeaderCopyStatus(
            "invalid",
            f"CRC mismatch (stored 0x{stored_crc:08x}, computed 0x{computed_crc:08x})",
            stored_crc,
            computed_crc,
        ), None
    version, copy_size, cap, nonce, boot_id = struct.unpack_from("<HHIIQ", h, 4)
    if version != LAYOUT_VERSION:
        return HeaderCopyStatus("invalid", f"unsupported version {version}", stored_crc, computed_crc), None
    if copy_size != HEADER_COPY_SIZE:
        return HeaderCopyStatus("invalid", f"unexpected copy_size {copy_size}", stored_crc, computed_crc), None
    policy = h[24]
    trig_level = h[25]
    bid_len = h[26]
    if cap < RECORD_HEADER_SIZE + 4 or (cap % 4) != 0 or cap > MAX_CAPACITY:
        return HeaderCopyStatus("invalid", f"invalid capacity {cap}", stored_crc, computed_crc), None
    if cap > len(data) - DATA_OFFSET:
        return HeaderCopyStatus(
            "invalid",
            f"capacity {cap} exceeds image data area ({len(data) - DATA_OFFSET} bytes)",
            stored_crc,
            computed_crc,
        ), None
    if bid_len > MAX_BUILD_ID:
        return HeaderCopyStatus("invalid", f"build_id_len {bid_len} exceeds {MAX_BUILD_ID}", stored_crc, computed_crc), None
    if policy > 1:
        return HeaderCopyStatus("invalid", f"unknown overflow policy {policy}", stored_crc, computed_crc), None
    build_id = bytes(h[28 : 28 + bid_len])
    clk_id, clk_kind, clk_sync, clk_bits = h[60], h[61], h[62], h[63]
    clk_freq, clk_unc, post_trig = struct.unpack_from("<QII", h, 64)
    hdr = FlightHeader(
        version=version,
        copy_size=copy_size,
        capacity=cap,
        nonce=nonce,
        boot_id=boot_id,
        policy=policy,
        trigger_level=trig_level,
        build_id=build_id,
        clock=ClockDomain(clk_id, clk_kind, clk_sync, clk_bits, clk_freq, clk_unc),
        post_trigger_records=post_trig,
        crc=stored_crc,
    )
    return HeaderCopyStatus("valid", crc_stored=stored_crc, crc_computed=computed_crc), hdr


def _read_control(data: bytes) -> ControlStats:
    (
        head,
        next_seq,
        committed,
        dropped,
        failed,
        tw,
        trig_seq,
        trig_code,
        post_rem,
        triggers,
        freeze_seq,
    ) = struct.unpack_from("<11I", data, CONTROL_OFFSET)
    return ControlStats(
        frozen=bool(head & _HEAD_FROZEN),
        in_flight=(head & _HEAD_INFLIGHT_MASK) >> _HEAD_INFLIGHT_SHIFT,
        head_offset=head & _HEAD_OFFSET_MASK,
        reason=tw & 0xFF,
        trigger_level=(tw >> 8) & 0xFF,
        freeze_cause=(tw >> 16) & 0xFF,
        trigger_sequence=trig_seq,
        trigger_code=trig_code,
        post_remaining=post_rem,
        triggers=triggers,
        committed=committed,
        dropped=dropped,
        failed_commits=failed,
        next_sequence=next_seq,
        freeze_sequence=freeze_seq,
    )


def _signed_diff32(a: int, b: int) -> int:
    d = (a - b) & 0xFFFFFFFF
    return d - 0x100000000 if d >= 0x80000000 else d


def parse_flight_image(data: bytes) -> FlightImage:
    """Parse and scan a raw flight-recorder retained-RAM image."""
    min_size = DATA_OFFSET + RECORD_HEADER_SIZE + 4
    if len(data) < min_size:
        raise FlightError(
            f"image too small ({len(data)} bytes; minimum flight-recorder region is {min_size} bytes)"
        )
    st_a, hdr_a = _check_header_copy(data, PRIMARY_HEADER_OFFSET)
    st_b, hdr_b = _check_header_copy(data, BACKUP_HEADER_OFFSET)
    if hdr_a is not None:
        hdr = hdr_a
        repaired = False
    elif hdr_b is not None:
        hdr = hdr_b
        repaired = True
    elif st_a.state == "absent" and st_b.state == "absent":
        raise FlightError("image is not formatted (no CLFR header magic in primary or backup copy)")
    else:
        raise FlightError(
            f"corrupt flight-recorder headers (primary: {st_a.state} [{st_a.reason}]; "
            f"backup: {st_b.state} [{st_b.reason}])"
        )

    control = _read_control(data)
    area = data[DATA_OFFSET : DATA_OFFSET + hdr.capacity]
    cap = hdr.capacity
    records: List[FlightRecord] = []
    anomalies: List[FlightAnomaly] = []
    uncommitted = 0
    corrupt = 0

    off = 0
    while off + RECORD_HEADER_SIZE <= cap:
        w0, seq, length, stored_crc = struct.unpack_from("<IIII", area, off)
        state = w0 & 0xFF
        plausible = (
            (w0 >> 8) == (seq & 0x00FFFFFF)
            and length != 0
            and length <= cap - off - RECORD_HEADER_SIZE
        )
        if not plausible:
            off += 4
            continue
        if state in (STATE_RESERVED, STATE_ABORTED):
            uncommitted += 1
            sname = STATE_NAMES[state]
            anomalies.append(FlightAnomaly(off, seq, length, sname, f"{sname} record (not committed)"))
            off += 4
            continue
        if state != STATE_COMMITTED:
            off += 4
            continue
        crc = zlib.crc32(area[off + 4 : off + 12], hdr.nonce) & 0xFFFFFFFF
        payload = bytes(area[off + RECORD_HEADER_SIZE : off + RECORD_HEADER_SIZE + length])
        crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
        if crc != stored_crc:
            corrupt += 1
            anomalies.append(
                FlightAnomaly(
                    off,
                    seq,
                    length,
                    "corrupt",
                    f"CRC mismatch (stored 0x{stored_crc:08x}, computed 0x{crc:08x})",
                )
            )
            off += 4
            continue
        records.append(FlightRecord(off, seq, length, stored_crc, payload))
        off += record_footprint(length)

    if len(records) > 1:
        newest = records[0].sequence
        for r in records[1:]:
            if _signed_diff32(r.sequence, newest) > 0:
                newest = r.sequence
        records.sort(key=lambda r: (newest - r.sequence) & 0xFFFFFFFF, reverse=True)

    return FlightImage(
        region_size=len(data),
        header=hdr,
        primary_status=st_a,
        backup_status=st_b,
        header_repaired=repaired,
        control=control,
        records=records,
        anomalies=anomalies,
        uncommitted=uncommitted,
        corrupt=corrupt,
    )


def _synthetic_session(hdr: FlightHeader) -> Session:
    domains: Dict[int, ClockDomain] = {}
    if 1 <= hdr.clock.counter_bits <= 64:
        domains[hdr.clock.id] = hdr.clock
    return Session(
        index=0,
        format_version=1,
        build_id=hdr.build_id,
        boot_id=hdr.boot_id,
        domains=domains,
        offset=0,
    )


def decode_flight_records(
    img: FlightImage, dictionary: Optional[Dictionary]
) -> Tuple[List[dict], List[str]]:
    """Decode committed payloads as Clio wire records when possible."""
    sess = _synthetic_session(img.header)
    tc = TimeConverter()
    json_recs: List[dict] = []
    text_lines: List[str] = []
    for rec in img.records:
        try:
            wire_rec, _ = parse_record(rec.payload, exact=True)
        except WireError as exc:
            json_recs.append({
                "offset": rec.offset,
                "flight_sequence": rec.sequence,
                "length": rec.length,
                "crc": rec.crc,
                "decoded": None,
                "raw_hex": rec.payload.hex(),
                "decode_note": str(exc),
            })
            text_lines.append(
                f"  [off=0x{rec.offset:x} fseq={rec.sequence} len={rec.length}] "
                f"<opaque payload: {exc}> {rec.payload.hex()[:80]}"
            )
            continue
        ext = tc.extend(sess, wire_rec)
        entry = Entry(DATA_OFFSET + rec.offset, wire_rec, sess, ext)
        rr = render(entry, dictionary)
        json_recs.append({
            "offset": rec.offset,
            "flight_sequence": rec.sequence,
            "length": rec.length,
            "crc": rec.crc,
            "decoded": json_record(entry, dictionary, rr),
        })
        text_lines.append(
            f"  [off=0x{rec.offset:x} fseq={rec.sequence}] {text_line(entry, dictionary, rr)}"
        )
    return json_recs, text_lines


def to_json(img: FlightImage, dictionary: Optional[Dictionary]) -> dict:
    recs, _ = decode_flight_records(img, dictionary)
    return {
        "region_size": img.region_size,
        "header": img.header.to_json(),
        "headers_status": {
            "primary": img.primary_status.to_json(),
            "backup": img.backup_status.to_json(),
            "repaired": img.header_repaired,
        },
        "control": img.control.to_json(),
        "scan": {
            "committed": len(img.records),
            "uncommitted": img.uncommitted,
            "corrupt": img.corrupt,
            "anomalies": [a.to_json() for a in img.anomalies],
        },
        "records": recs,
    }


def format_text(img: FlightImage, dictionary: Optional[Dictionary]) -> str:
    h = img.header
    c = img.control
    _, rec_lines = decode_flight_records(img, dictionary)
    L = [
        "Flight Recorder Image",
        "=====================",
        f"region size: {img.region_size} bytes (data capacity: {h.capacity} bytes)",
        f"header: magic=CLFR version={h.version} nonce=0x{h.nonce:08x} crc=0x{h.crc:08x}",
        f"  primary (A): {img.primary_status.state}"
        + (f" ({img.primary_status.reason})" if img.primary_status.reason else ""),
        f"  backup  (B): {img.backup_status.state}"
        + (f" ({img.backup_status.reason})" if img.backup_status.reason else ""),
    ]
    if img.header_repaired:
        L.append("  WARNING: primary header invalid; decoded using backup copy B")
    trig_lvl = "off" if h.trigger_level == 0xFF else level_name(h.trigger_level)
    L += [
        f"boot id: {h.boot_id}",
        f"build id: {h.build_id.hex() if h.build_id else '(none)'}",
        f"policy: {h.policy_name}, trigger level: {trig_lvl}, "
        f"post-trigger records: {h.post_trigger_records}",
        f"clock: {h.clock.describe()}",
        "",
        "Control block (hints, not CRC-protected):",
        f"  state: {'FROZEN' if c.frozen else 'recording'} "
        f"(freeze cause: {TRIGGER_REASON_NAMES.get(c.freeze_cause, c.freeze_cause)}, "
        f"in_flight={c.in_flight}, head_offset=0x{c.head_offset:x})",
        f"  trigger: reason={TRIGGER_REASON_NAMES.get(c.reason, c.reason)} "
        f"seq={c.trigger_sequence} code=0x{c.trigger_code:x} count={c.triggers} "
        f"post_remaining={c.post_remaining}",
        f"  counters: committed={c.committed} dropped={c.dropped} "
        f"failed_commits={c.failed_commits} next_seq={c.next_sequence} "
        f"freeze_seq={c.freeze_sequence}",
        "",
        f"Scan: {len(img.records)} committed, {img.uncommitted} uncommitted/partial, "
        f"{img.corrupt} corrupt",
    ]
    for a in img.anomalies:
        L.append(f"  anomaly at data+0x{a.offset:x} (seq={a.sequence}, len={a.length}): "
                 f"{a.kind} - {a.detail}")
    if rec_lines:
        L.append("")
        L.append("Records (oldest first):")
        L.extend(rec_lines)
    return "\n".join(L) + "\n"
