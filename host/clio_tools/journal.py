# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Persistent flash journal image parser and inspector.

Matches the binary layout and recovery rules in src/journal/journal.cpp.
Pure standard library.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from typing import List, Optional, Tuple

from .dictionary import Dictionary
from .model import Entry, TimeConverter
from .render import json_record, render, text_line
from .wire import CAPTURE_MAGIC, WireError, crc32, encode_frame, parse_record

BLOCK_MAGIC = 0x424A4C43  # "CLJB"
RECORD_MAGIC = 0x524A4C43  # "CLJR"
COMMIT_MAGIC = 0x434A4C43  # "CLJC"
LAYOUT_VERSION = 1
BLOCK_HEADER_SIZE = 32
RECORD_HEADER_SIZE = 24
COMMIT_SIZE = 8


class JournalError(ValueError):
    """Malformed or incompatible flash journal image."""


def align_up(v: int, a: int) -> int:
    return ((v + a - 1) // a) * a


def _signed_diff32(a: int, b: int) -> int:
    d = (a - b) & 0xFFFFFFFF
    return d - 0x100000000 if d >= 0x80000000 else d


@dataclass
class BlockInfo:
    index: int
    offset: int
    state: str  # "valid", "erased", "corrupt", "foreign"
    in_chain: bool = False
    journal_id: Optional[int] = None
    block_seq: Optional[int] = None
    first_seq: Optional[int] = None
    erase_size: Optional[int] = None
    program_size: Optional[int] = None
    crc: Optional[int] = None
    end_kind: Optional[str] = None  # "clean", "full", "torn"
    torn_tail: bool = False
    committed_count: int = 0
    incomplete_count: int = 0
    reason: Optional[str] = None

    def to_json(self) -> dict:
        out = {
            "index": self.index,
            "offset": self.offset,
            "state": self.state,
            "in_chain": self.in_chain,
            "journal_id": self.journal_id,
            "block_seq": self.block_seq,
            "first_seq": self.first_seq,
            "erase_size": self.erase_size,
            "program_size": self.program_size,
            "crc": self.crc,
            "end_kind": self.end_kind,
            "torn_tail": self.torn_tail,
            "committed_count": self.committed_count,
            "incomplete_count": self.incomplete_count,
        }
        if self.reason is not None:
            out["reason"] = self.reason
        return out


@dataclass
class JournalRecord:
    block_index: int
    block_seq: int
    offset: int  # absolute byte offset in image
    sequence: int
    length: int
    payload_crc: int
    header_crc: int
    payload: bytes


@dataclass
class TornWrite:
    block_index: int
    block_seq: int
    offset: int
    sequence: Optional[int]
    length: Optional[int]
    reason: str

    def to_json(self) -> dict:
        return {
            "block_index": self.block_index,
            "block_seq": self.block_seq,
            "offset": self.offset,
            "sequence": self.sequence,
            "length": self.length,
            "reason": self.reason,
        }


@dataclass
class JournalImage:
    image_size: int
    erase_size: int
    program_size: int
    erased_value: int
    journal_id: Optional[int]
    nblocks: int
    blocks: List[BlockInfo] = field(default_factory=list)
    chain_order: List[int] = field(default_factory=list)
    records: List[JournalRecord] = field(default_factory=list)
    torn_writes: List[TornWrite] = field(default_factory=list)
    gaps: List[Tuple[int, int]] = field(default_factory=list)  # (prev_seq, next_seq)


def _parse_block_header(
    block: bytes, idx: int, offset: int, erase_size: int, program_size: Optional[int], erased_value: int
) -> BlockInfo:
    if all(b == erased_value for b in block):
        return BlockInfo(idx, offset, "erased")
    h = block[:BLOCK_HEADER_SIZE]
    magic, version, size, jid, bseq, fseq, esize, psize, stored_crc = struct.unpack_from(
        "<IHHIIIIII", h, 0
    )
    if magic != BLOCK_MAGIC:
        return BlockInfo(idx, offset, "corrupt", reason=f"bad magic 0x{magic:08x}")
    calc_crc = crc32(h[:28])
    if stored_crc != calc_crc:
        return BlockInfo(
            idx, offset, "corrupt",
            reason=f"header CRC mismatch (stored 0x{stored_crc:08x}, computed 0x{calc_crc:08x})",
        )
    if version != LAYOUT_VERSION:
        return BlockInfo(idx, offset, "corrupt", reason=f"unsupported version {version}")
    if size != BLOCK_HEADER_SIZE:
        return BlockInfo(idx, offset, "corrupt", reason=f"unexpected header size {size}")
    if jid == 0:
        return BlockInfo(idx, offset, "corrupt", reason="journal_id is 0")
    if esize != erase_size:
        return BlockInfo(
            idx, offset, "corrupt",
            reason=f"block erase_size {esize} != expected {erase_size}",
        )
    if psize == 0 or (erase_size % psize) != 0:
        return BlockInfo(idx, offset, "corrupt", reason=f"invalid program_size {psize}")
    if program_size is not None and psize != program_size:
        return BlockInfo(
            idx, offset, "corrupt",
            reason=f"block program_size {psize} != expected {program_size}",
        )
    return BlockInfo(
        index=idx,
        offset=offset,
        state="valid",
        journal_id=jid,
        block_seq=bseq,
        first_seq=fseq,
        erase_size=esize,
        program_size=psize,
        crc=stored_crc,
    )


def parse_journal_image(
    data: bytes,
    erase_size: int,
    *,
    program_size: Optional[int] = None,
    journal_id: Optional[int] = None,
    erased_value: int = 0xFF,
) -> JournalImage:
    """Parse and validate a raw flash journal image."""
    if erase_size <= 0:
        raise JournalError(f"erase_size must be positive (got {erase_size})")
    if program_size is not None and (program_size <= 0 or (erase_size % program_size) != 0):
        raise JournalError(
            f"program_size {program_size} must be positive and divide erase_size {erase_size}"
        )
    if len(data) < erase_size or (len(data) % erase_size) != 0:
        raise JournalError(
            f"image size {len(data)} is not a non-zero multiple of erase_size {erase_size}"
        )
    nblocks = len(data) // erase_size
    if nblocks < 2:
        raise JournalError(f"journal requires at least 2 erase blocks (image has {nblocks})")

    blocks: List[BlockInfo] = []
    for idx in range(nblocks):
        off = idx * erase_size
        blocks.append(
            _parse_block_header(data[off : off + erase_size], idx, off, erase_size, program_size, erased_value)
        )

    valid_blocks = [b for b in blocks if b.state == "valid"]
    if journal_id is not None:
        for b in valid_blocks:
            if b.journal_id != journal_id:
                b.state = "foreign"
                b.reason = f"journal_id 0x{b.journal_id:x} != expected 0x{journal_id:x}"
        valid_blocks = [b for b in blocks if b.state == "valid"]

    # Determine newest valid block to establish journal_id and program_size if not given.
    newest: Optional[BlockInfo] = None
    for b in valid_blocks:
        if newest is None or _signed_diff32(b.block_seq, newest.block_seq) > 0:
            newest = b

    if newest is None:
        eff_psize = program_size if program_size is not None else 1
        return JournalImage(
            image_size=len(data),
            erase_size=erase_size,
            program_size=eff_psize,
            erased_value=erased_value,
            journal_id=journal_id,
            nblocks=nblocks,
            blocks=blocks,
        )

    eff_jid = newest.journal_id if journal_id is None else journal_id
    eff_psize = newest.program_size if program_size is None else program_size

    # Mark blocks belonging to other journals as foreign.
    for b in blocks:
        if b.state == "valid" and b.journal_id != eff_jid:
            b.state = "foreign"
            b.reason = f"journal_id 0x{b.journal_id:x} != active 0x{eff_jid:x}"
        elif b.state == "valid" and b.program_size != eff_psize:
            b.state = "corrupt"
            b.reason = f"program_size {b.program_size} != active {eff_psize}"

    hsize = align_up(BLOCK_HEADER_SIZE, eff_psize)
    msize = align_up(COMMIT_SIZE, eff_psize)
    max_payload = erase_size - hsize - msize - RECORD_HEADER_SIZE
    if max_payload < 1:
        raise JournalError(
            f"erase_size {erase_size} too small for program_size {eff_psize}"
        )

    def footprint(length: int) -> int:
        return align_up(RECORD_HEADER_SIZE + length, eff_psize) + msize

    # Walk blocks in oldest-to-newest chain order matching journal::for_each().
    chain_order: List[int] = []
    records: List[JournalRecord] = []
    torn_writes: List[TornWrite] = []
    gaps: List[Tuple[int, int]] = []
    last_seq: Optional[int] = None

    for k in range(nblocks - 1, -1, -1):
        idx = (newest.index + nblocks - k) % nblocks
        blk = blocks[idx]
        expected_bseq = (newest.block_seq - k) & 0xFFFFFFFF
        if blk.state != "valid" or blk.block_seq != expected_bseq:
            continue
        blk.in_chain = True
        chain_order.append(idx)
        base = blk.offset
        raw_blk = data[base : base + erase_size]
        pos = hsize
        expected_seq = blk.first_seq

        while True:
            if pos + footprint(1) > erase_size:
                blk.end_kind = "full"
                break
            rh = raw_blk[pos : pos + RECORD_HEADER_SIZE]
            if all(b == erased_value for b in rh):
                blk.end_kind = "clean"
                if any(b != erased_value for b in raw_blk[pos:]):
                    blk.torn_tail = True
                    torn_writes.append(
                        TornWrite(idx, blk.block_seq, base + pos, None, None,
                                  "non-erased bytes after clean record boundary (torn tail)")
                    )
                break
            rmagic, rlen, rseq, rbseq, payload_crc, header_crc = struct.unpack_from("<6I", rh, 0)
            calc_hcrc = zlib.crc32(rh[:20], eff_jid) & 0xFFFFFFFF
            fp = footprint(rlen) if 0 < rlen <= max_payload else 0
            if (
                rmagic != RECORD_MAGIC
                or header_crc != calc_hcrc
                or rbseq != blk.block_seq
                or rseq != expected_seq
                or rlen == 0
                or rlen > max_payload
                or pos + fp > erase_size
            ):
                blk.end_kind = "torn"
                blk.incomplete_count += 1
                torn_writes.append(
                    TornWrite(
                        idx,
                        blk.block_seq,
                        base + pos,
                        None,
                        None,
                        "torn or corrupt record header",
                    )
                )
                break

            payload = bytes(raw_blk[pos + RECORD_HEADER_SIZE : pos + RECORD_HEADER_SIZE + rlen])
            calc_pcrc = zlib.crc32(payload, eff_jid) & 0xFFFFFFFF
            m_off = pos + align_up(RECORD_HEADER_SIZE + rlen, eff_psize)
            m_magic, m_inv = struct.unpack_from("<II", raw_blk, m_off)
            payload_ok = calc_pcrc == payload_crc
            commit_ok = m_magic == COMMIT_MAGIC and m_inv == (~header_crc & 0xFFFFFFFF)

            if payload_ok and commit_ok:
                if last_seq is not None and rseq != ((last_seq + 1) & 0xFFFFFFFF):
                    gaps.append((last_seq, rseq))
                last_seq = rseq
                blk.committed_count += 1
                records.append(
                    JournalRecord(idx, blk.block_seq, base + pos, rseq, rlen, payload_crc, header_crc, payload)
                )
            else:
                blk.incomplete_count += 1
                reasons = []
                if not payload_ok:
                    reasons.append(
                        f"payload CRC mismatch (stored 0x{payload_crc:08x}, computed 0x{calc_pcrc:08x})"
                    )
                if not commit_ok:
                    reasons.append("missing or corrupt commit marker")
                torn_writes.append(
                    TornWrite(idx, blk.block_seq, base + pos, rseq, rlen, "; ".join(reasons))
                )
            pos += fp
            expected_seq = (expected_seq + 1) & 0xFFFFFFFF

    return JournalImage(
        image_size=len(data),
        erase_size=erase_size,
        program_size=eff_psize,
        erased_value=erased_value,
        journal_id=eff_jid,
        nblocks=nblocks,
        blocks=blocks,
        chain_order=chain_order,
        records=records,
        torn_writes=torn_writes,
        gaps=gaps,
    )


def export_capture_bytes(img: JournalImage) -> bytes:
    """Build a CLIOCAP1 capture file from committed journal records, oldest first."""
    out = bytearray(CAPTURE_MAGIC)
    for rec in img.records:
        out += encode_frame(rec.payload)
    return bytes(out)


def decode_journal_records(
    img: JournalImage, dictionary: Optional[Dictionary]
) -> Tuple[List[dict], List[str]]:
    tc = TimeConverter()
    json_recs: List[dict] = []
    text_lines: List[str] = []
    for rec in img.records:
        try:
            wire_rec, _ = parse_record(rec.payload, exact=True)
        except WireError as exc:
            json_recs.append({
                "block_index": rec.block_index,
                "block_seq": rec.block_seq,
                "offset": rec.offset,
                "journal_sequence": rec.sequence,
                "length": rec.length,
                "payload_crc": rec.payload_crc,
                "decoded": None,
                "raw_hex": rec.payload.hex(),
                "decode_note": str(exc),
            })
            text_lines.append(
                f"  [blk={rec.block_index} jseq={rec.sequence} len={rec.length}] "
                f"<opaque payload: {exc}> {rec.payload.hex()[:80]}"
            )
            continue
        ext = tc.extend(None, wire_rec)
        entry = Entry(rec.offset, wire_rec, None, ext)
        rr = render(entry, dictionary)
        json_recs.append({
            "block_index": rec.block_index,
            "block_seq": rec.block_seq,
            "offset": rec.offset,
            "journal_sequence": rec.sequence,
            "length": rec.length,
            "payload_crc": rec.payload_crc,
            "decoded": json_record(entry, dictionary, rr),
        })
        text_lines.append(
            f"  [blk={rec.block_index} jseq={rec.sequence}] {text_line(entry, dictionary, rr)}"
        )
    return json_recs, text_lines


def to_json(img: JournalImage, dictionary: Optional[Dictionary]) -> dict:
    recs, _ = decode_journal_records(img, dictionary)
    return {
        "image_size": img.image_size,
        "erase_size": img.erase_size,
        "program_size": img.program_size,
        "erased_value": img.erased_value,
        "journal_id": img.journal_id,
        "nblocks": img.nblocks,
        "chain_order": img.chain_order,
        "blocks": [b.to_json() for b in img.blocks],
        "summary": {
            "committed": len(img.records),
            "torn_writes": len(img.torn_writes),
            "gaps": len(img.gaps),
            "corrupt_blocks": sum(1 for b in img.blocks if b.state == "corrupt"),
            "erased_blocks": sum(1 for b in img.blocks if b.state == "erased"),
            "active_blocks": len(img.chain_order),
        },
        "torn_writes": [t.to_json() for t in img.torn_writes],
        "gaps": [{"after_sequence": a, "next_sequence": b} for a, b in img.gaps],
        "records": recs,
    }


def format_text(img: JournalImage, dictionary: Optional[Dictionary]) -> str:
    _, rec_lines = decode_journal_records(img, dictionary)
    jid_str = f"0x{img.journal_id:08x}" if img.journal_id is not None else "(none)"
    L = [
        "Flash Journal Image",
        "===================",
        f"image size: {img.image_size} bytes ({img.nblocks} blocks x {img.erase_size} bytes, "
        f"program_size={img.program_size}, erased=0x{img.erased_value:02x})",
        f"journal id: {jid_str}",
        f"active block chain (oldest -> newest): {img.chain_order or '(none)'}",
        "",
        "Blocks:",
    ]
    for b in img.blocks:
        if b.state == "valid":
            tag = "active" if b.in_chain else "stale"
            tail = " [TORN TAIL]" if b.torn_tail else ""
            L.append(
                f"  block {b.index:<3} @0x{b.offset:06x}: {b.state} ({tag}) "
                f"bseq={b.block_seq} first_seq={b.first_seq} end={b.end_kind or '-'} "
                f"committed={b.committed_count} incomplete={b.incomplete_count}{tail}"
            )
        else:
            reason = f" ({b.reason})" if b.reason else ""
            L.append(f"  block {b.index:<3} @0x{b.offset:06x}: {b.state}{reason}")
    L += [
        "",
        f"Summary: {len(img.records)} committed records, {len(img.torn_writes)} torn/incomplete, "
        f"{len(img.gaps)} sequence gaps",
    ]
    for t in img.torn_writes:
        seq_str = f" seq={t.sequence}" if t.sequence is not None else ""
        L.append(f"  torn write in block {t.block_index} (bseq={t.block_seq}) "
                 f"@0x{t.offset:x}{seq_str}: {t.reason}")
    for a, b in img.gaps:
        L.append(f"  sequence gap: {a} -> {b}")
    if rec_lines:
        L.append("")
        L.append("Records (oldest first):")
        L.extend(rec_lines)
    return "\n".join(L) + "\n"
