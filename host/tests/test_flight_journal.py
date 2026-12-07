# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Tests for `clio flight` and `clio journal` binary image inspectors."""

from __future__ import annotations

import json
import struct
import zlib

import pytest

from conftest import BUILD_ID, LOG_LINK
from clio_tools.flight import (
    BACKUP_HEADER_OFFSET,
    CONTROL_OFFSET,
    DATA_OFFSET,
    FLIGHT_MAGIC,
    HEADER_COPY_SIZE,
    LAYOUT_VERSION as FLIGHT_VERSION,
    PRIMARY_HEADER_OFFSET,
    RECORD_HEADER_SIZE as FLIGHT_REC_HDR,
    STATE_ABORTED,
    STATE_COMMITTED,
    STATE_RESERVED,
    FlightError,
    parse_flight_image,
    record_footprint,
)
from clio_tools.journal import (
    BLOCK_HEADER_SIZE,
    BLOCK_MAGIC,
    COMMIT_MAGIC,
    LAYOUT_VERSION as JOURNAL_VERSION,
    RECORD_HEADER_SIZE as JOURNAL_REC_HDR,
    RECORD_MAGIC,
    JournalError,
    align_up,
    parse_journal_image,
)
from clio_tools.wire import KIND_LOG, crc32, encode_record


# --- helpers to construct exact device-layout images -------------------------------------------


def make_flight_header(
    capacity: int,
    *,
    nonce: int = 0x12345678,
    boot_id: int = 42,
    policy: int = 0,
    trigger_level: int = 5,
    build_id: bytes = BUILD_ID,
    clock_id: int = 0,
    clock_kind: int = 1,
    clock_sync: int = 0,
    clock_bits: int = 64,
    clock_freq: int = 1_000_000,
    clock_unc: int = 0xFFFFFFFF,
    post_trigger: int = 4,
) -> bytes:
    h = bytearray(HEADER_COPY_SIZE)
    struct.pack_into("<IHHIIQ", h, 0, FLIGHT_MAGIC, FLIGHT_VERSION, HEADER_COPY_SIZE, capacity, nonce, boot_id)
    h[24] = policy
    h[25] = trigger_level
    h[26] = len(build_id)
    h[28 : 28 + len(build_id)] = build_id
    h[60] = clock_id
    h[61] = clock_kind
    h[62] = clock_sync
    h[63] = clock_bits
    struct.pack_into("<QII", h, 64, clock_freq, clock_unc, post_trigger)
    struct.pack_into("<I", h, 92, crc32(bytes(h[:92])))
    return bytes(h)


def make_flight_record(seq: int, payload: bytes, nonce: int, *, state: int = STATE_COMMITTED, bad_crc: bool = False) -> bytes:
    w0 = state | ((seq & 0x00FFFFFF) << 8)
    hdr_mid = struct.pack("<II", seq, len(payload))
    crc = zlib.crc32(hdr_mid, nonce) & 0xFFFFFFFF
    crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
    if bad_crc:
        crc ^= 0xDEADBEEF
    raw = struct.pack("<IIII", w0, seq, len(payload), crc) + payload
    pad = record_footprint(len(payload)) - len(raw)
    return raw + b"\x00" * pad


def build_flight_image(
    records,
    *,
    capacity: int = 512,
    nonce: int = 0xAABBCCDD,
    corrupt_primary: bool = False,
    corrupt_backup: bool = False,
    frozen: bool = True,
    freeze_cause: int = 3,
    trigger_reason: int = 1,
) -> bytes:
    buf = bytearray(DATA_OFFSET + capacity)
    hdr = make_flight_header(capacity, nonce=nonce)
    buf[PRIMARY_HEADER_OFFSET : PRIMARY_HEADER_OFFSET + HEADER_COPY_SIZE] = hdr
    buf[BACKUP_HEADER_OFFSET : BACKUP_HEADER_OFFSET + HEADER_COPY_SIZE] = hdr
    if corrupt_primary:
        buf[PRIMARY_HEADER_OFFSET + 10] ^= 0xFF
    if corrupt_backup:
        buf[BACKUP_HEADER_OFFSET + 10] ^= 0xFF

    off = 0
    for rec_bytes in records:
        buf[DATA_OFFSET + off : DATA_OFFSET + off + len(rec_bytes)] = rec_bytes
        off += len(rec_bytes)

    head = (1 << 31 if frozen else 0) | (2 << 24) | (off & 0x00FFFFFF)
    tw = (trigger_reason & 0xFF) | (5 << 8) | ((freeze_cause & 0xFF) << 16)
    struct.pack_into(
        "<11I",
        buf,
        CONTROL_OFFSET,
        head,
        len(records),
        len(records),
        1,
        0,
        tw,
        0,
        0xCAFE,
        0,
        1,
        len(records),
    )
    return bytes(buf)


def make_journal_block_header(
    journal_id: int,
    block_seq: int,
    first_seq: int,
    erase_size: int,
    program_size: int,
) -> bytes:
    h = bytearray(BLOCK_HEADER_SIZE)
    struct.pack_into(
        "<IHHIIIII",
        h,
        0,
        BLOCK_MAGIC,
        JOURNAL_VERSION,
        BLOCK_HEADER_SIZE,
        journal_id,
        block_seq,
        first_seq,
        erase_size,
        program_size,
    )
    struct.pack_into("<I", h, 28, crc32(bytes(h[:28])))
    return bytes(h)


def write_journal_record(
    blk: bytearray,
    pos: int,
    journal_id: int,
    block_seq: int,
    seq: int,
    payload: bytes,
    program_size: int,
    *,
    corrupt_payload: bool = False,
    omit_commit: bool = False,
    corrupt_commit: bool = False,
) -> int:
    pcrc = zlib.crc32(payload, journal_id) & 0xFFFFFFFF
    h = bytearray(JOURNAL_REC_HDR)
    struct.pack_into("<IIIII", h, 0, RECORD_MAGIC, len(payload), seq, block_seq, pcrc)
    hcrc = zlib.crc32(bytes(h[:20]), journal_id) & 0xFFFFFFFF
    struct.pack_into("<I", h, 20, hcrc)

    body = bytes(h) + payload
    if corrupt_payload:
        ba = bytearray(body)
        ba[-1] ^= 0x55
        body = bytes(ba)
    padded_len = align_up(len(body), program_size)
    blk[pos : pos + padded_len] = body + b"\x00" * (padded_len - len(body))

    msize = align_up(8, program_size)
    m_off = pos + padded_len
    if not omit_commit:
        inv = (~hcrc & 0xFFFFFFFF) ^ (1 if corrupt_commit else 0)
        marker = struct.pack("<II", COMMIT_MAGIC, inv)
        blk[m_off : m_off + msize] = marker + b"\x00" * (msize - len(marker))

    return m_off + msize


# --- flight recorder tests ---------------------------------------------------------------------


def test_flight_parse_and_cli_text_and_json(tmp_path, fw, clio):
    _, dict_path = fw
    nonce = 0x11223344
    r0 = encode_record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
                       sequence=0, args=[("u", 100), ("s", "full")], timestamp=1000)
    r1 = encode_record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
                       sequence=1, args=[("u", 1000), ("s", "half")], timestamp=2000)
    img_bytes = build_flight_image(
        [
            make_flight_record(10, r0, nonce),
            make_flight_record(11, r1, nonce),
            make_flight_record(12, b"\xDE\xAD\xBE\xEF", nonce),  # opaque payload
        ],
        nonce=nonce,
    )
    img_path = tmp_path / "flight.bin"
    img_path.write_bytes(img_bytes)

    rc, out, err = clio("flight", img_path, "--dict", dict_path, "--strict")
    assert rc == 0, err
    assert "primary (A): valid" in out
    assert "backup  (B): valid" in out
    assert "FROZEN" in out
    assert "link up speed=100 duplex=full" in out
    assert "link up speed=1000 duplex=half" in out
    assert "deadbeef" in out

    rc, out_json, err = clio("flight", img_path, "--dict", dict_path, "--format", "json")
    assert rc == 0, err
    doc = json.loads(out_json)
    assert doc["header"]["nonce"] == nonce
    assert doc["headers_status"]["repaired"] is False
    assert doc["control"]["frozen"] is True
    assert doc["control"]["freeze_cause"] == "fault"
    assert doc["scan"]["committed"] == 3
    assert doc["scan"]["corrupt"] == 0
    assert doc["records"][0]["decoded"]["text"] == "link up speed=100 duplex=full"
    assert doc["records"][2]["decoded"] is None
    assert doc["records"][2]["raw_hex"] == "deadbeef"


def test_flight_dual_header_failover_and_anomalies(tmp_path, clio):
    nonce = 0x55667788
    r0 = encode_record(KIND_LOG, sequence=0, args=[("u", 1)])
    img_bytes = build_flight_image(
        [
            make_flight_record(0xFFFFFFFF, r0, nonce),
            make_flight_record(0x00000000, r0, nonce),  # wraps around 2^32
            make_flight_record(1, r0, nonce, state=STATE_RESERVED),
            make_flight_record(2, r0, nonce, state=STATE_ABORTED),
            make_flight_record(3, r0, nonce, bad_crc=True),
        ],
        nonce=nonce,
        corrupt_primary=True,
    )
    img_path = tmp_path / "repaired.bin"
    img_path.write_bytes(img_bytes)

    rc, out, err = clio("flight", img_path, "--format", "json", "--strict")
    assert rc == 3, err
    doc = json.loads(out)
    assert doc["headers_status"]["primary"]["state"] == "invalid"
    assert doc["headers_status"]["backup"]["state"] == "valid"
    assert doc["headers_status"]["repaired"] is True
    assert doc["scan"]["committed"] == 2
    assert doc["scan"]["uncommitted"] == 2
    assert doc["scan"]["corrupt"] == 1
    # Serial-number wrap order: 0xFFFFFFFF is older than 0x00000000
    assert [r["flight_sequence"] for r in doc["records"]] == [0xFFFFFFFF, 0]


def test_flight_rejects_unformatted_and_both_corrupt(tmp_path, clio):
    p = tmp_path / "blank.bin"
    p.write_bytes(b"\x00" * 512)
    rc, _, err = clio("flight", p)
    assert rc == 1 and "not formatted" in err

    both_bad = tmp_path / "corrupt.bin"
    both_bad.write_bytes(build_flight_image([], corrupt_primary=True, corrupt_backup=True))
    rc, _, err = clio("flight", both_bad)
    assert rc == 1 and "corrupt" in err

    with pytest.raises(FlightError, match="too small"):
        parse_flight_image(b"CLFR" + b"\x00" * 10)


# --- journal tests -----------------------------------------------------------------------------


def test_journal_multi_block_order_and_export_capture(tmp_path, fw, clio):
    _, dict_path = fw
    erase_size = 256
    program_size = 8
    jid = 0x10203040
    hsize = align_up(BLOCK_HEADER_SIZE, program_size)

    # 3 blocks: block 2 has bseq=1 (older), block 0 has bseq=2 (newer), block 1 is erased.
    b0 = bytearray(b"\xFF" * erase_size)
    b1 = bytearray(b"\xFF" * erase_size)
    b2 = bytearray(b"\xFF" * erase_size)

    r0 = encode_record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
                       sequence=0, args=[("u", 10), ("s", "half")])
    r1 = encode_record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
                       sequence=1, args=[("u", 100), ("s", "full")])
    r2 = encode_record(KIND_LOG, level=2, module=LOG_LINK.module_id, event_id=LOG_LINK.event_id,
                       sequence=2, args=[("u", 1000), ("s", "full")])

    hdr2 = make_journal_block_header(jid, block_seq=1, first_seq=0, erase_size=erase_size, program_size=program_size)
    b2[:len(hdr2)] = hdr2
    pos = write_journal_record(b2, hsize, jid, 1, 0, r0, program_size)
    write_journal_record(b2, pos, jid, 1, 1, r1, program_size)

    hdr0 = make_journal_block_header(jid, block_seq=2, first_seq=2, erase_size=erase_size, program_size=program_size)
    b0[:len(hdr0)] = hdr0
    write_journal_record(b0, hsize, jid, 2, 2, r2, program_size)

    img_path = tmp_path / "journal.bin"
    img_path.write_bytes(bytes(b0 + b1 + b2))
    cap_path = tmp_path / "out.cap"

    # Auto-detect program_size and journal_id
    rc, out, err = clio(
        "journal", img_path, "--erase-size", str(erase_size),
        "--dict", dict_path, "--export-capture", cap_path, "--strict",
    )
    assert rc == 0, err
    assert "active block chain (oldest -> newest): [2, 0]" in out
    assert "3 committed records, 0 torn/incomplete, 0 sequence gaps" in out
    assert "link up speed=10 duplex=half" in out
    assert "link up speed=1000 duplex=full" in out

    # JSON output
    rc, out_json, err = clio(
        "journal", img_path, "--erase-size", str(erase_size),
        "--program-size", str(program_size), "--dict", dict_path, "--format", "json",
    )
    assert rc == 0, err
    doc = json.loads(out_json)
    assert doc["journal_id"] == jid
    assert doc["program_size"] == program_size
    assert doc["chain_order"] == [2, 0]
    assert [r["journal_sequence"] for r in doc["records"]] == [0, 1, 2]
    assert doc["summary"]["erased_blocks"] == 1

    # Exported CLIOCAP1 capture decodes cleanly with `clio decode`
    rc, dec_out, err = clio("decode", cap_path, "-d", dict_path, "--strict")
    assert rc == 0, err
    assert "link up speed=10 duplex=half" in dec_out
    assert "link up speed=100 duplex=full" in dec_out
    assert "link up speed=1000 duplex=full" in dec_out


def test_journal_torn_writes_gaps_and_strict(tmp_path, clio):
    erase_size = 512
    program_size = 4
    jid = 7
    hsize = align_up(BLOCK_HEADER_SIZE, program_size)

    b0 = bytearray(b"\xFF" * erase_size)
    b1 = bytearray(b"\xFF" * erase_size)
    hdr0 = make_journal_block_header(jid, block_seq=1, first_seq=0, erase_size=erase_size, program_size=program_size)
    b0[:len(hdr0)] = hdr0
    r = encode_record(KIND_LOG, sequence=0, args=[("u", 1)])
    pos = write_journal_record(b0, hsize, jid, 1, 0, r, program_size)
    pos = write_journal_record(b0, pos, jid, 1, 1, r, program_size, omit_commit=True)
    pos = write_journal_record(b0, pos, jid, 1, 2, r, program_size, corrupt_payload=True)
    pos = write_journal_record(b0, pos, jid, 1, 3, r, program_size)
    # Non-erased torn tail byte after clean boundary
    b0[-1] = 0xAA

    # Block 1 has corrupt magic
    b1[0:4] = b"NOPE"

    img_path = tmp_path / "torn.bin"
    img_path.write_bytes(bytes(b0 + b1))

    rc, out_json, err = clio(
        "journal", img_path, "--erase-size", str(erase_size),
        "--format", "json", "--strict",
    )
    assert rc == 3, err
    doc = json.loads(out_json)
    assert doc["summary"]["committed"] == 2
    assert doc["summary"]["torn_writes"] == 3  # omit_commit + corrupt_payload + torn_tail
    assert doc["summary"]["gaps"] == 1  # seq 0 -> seq 3
    assert doc["summary"]["corrupt_blocks"] == 1
    assert doc["blocks"][0]["torn_tail"] is True
    assert doc["blocks"][1]["state"] == "corrupt"


def test_journal_invalid_geometry():
    with pytest.raises(JournalError, match="multiple of erase_size"):
        parse_journal_image(b"\xFF" * 300, erase_size=256)
    with pytest.raises(JournalError, match="at least 2 erase blocks"):
        parse_journal_image(b"\xFF" * 256, erase_size=256)
    with pytest.raises(JournalError, match="divide erase_size"):
        parse_journal_image(b"\xFF" * 512, erase_size=256, program_size=3)
