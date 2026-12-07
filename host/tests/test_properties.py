# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Property tests (hypothesis): round trips and robustness against arbitrary corruption."""

import math
import struct
import zlib

from hypothesis import HealthCheck, assume, given, settings
from hypothesis import strategies as st

from conftest import ALL_SITES
from clio_tools import crash, wire
from clio_tools.analyse import analyse
from clio_tools.dictionary import DictionaryError, scan_entries
from clio_tools.elf import ElfError, ElfFile
from clio_tools.encoder import build_elf, crash_record, dictionary_blob
from clio_tools.model import CaptureError, SequenceTracker, load_capture
from clio_tools.render import render
from clio_tools.trace_export import to_chrome

SETTINGS = settings(max_examples=400, deadline=None,
                    suppress_health_check=[HealthCheck.too_slow])

u64 = st.integers(0, (1 << 64) - 1)
i64 = st.integers(-(1 << 63), (1 << 63) - 1)
arg = st.one_of(
    st.tuples(st.just("b"), st.booleans()),
    st.tuples(st.just("u"), u64),
    st.tuples(st.just("i"), i64),
    st.tuples(st.just("f"), st.floats(width=32, allow_nan=False)),
    st.tuples(st.just("d"), st.floats(allow_nan=False)),
    st.tuples(st.just("s"), st.text(max_size=40)),
    st.tuples(st.just("B"), st.binary(max_size=40)),
    st.tuples(st.just("e"), i64),
    st.tuples(st.just("p"), u64),
    st.tuples(st.just("c"), st.integers(0, 255)),
)
record_kw = st.fixed_dictionaries({
    "kind": st.integers(1, 9),
    "level": st.integers(0, 8),
    "module": st.integers(0, 0xFFFF),
    "event_id": st.integers(0, 0xFFFFFFFF),
    "sequence": st.integers(0, 0xFFFFFFFF),
    "args": st.lists(arg, max_size=12),
    "timestamp": st.none() | u64,
    "clock_domain": st.integers(0, 255),
    "context": st.none() | st.integers(0, 0xFFFFFFFF),
    "core": st.none() | st.integers(0, 255),
    "truncated": st.booleans(),
    "interrupt": st.booleans(),
})


def same_value(char, a, b):
    if char == "f":
        return struct.pack("<f", a) == struct.pack("<f", b)
    if char == "d":
        return a == b or (math.isnan(a) and math.isnan(b))
    if char == "b":
        return bool(a) == b
    return a == b


@SETTINGS
@given(record_kw)
def test_record_round_trip(kw):
    kind = kw.pop("kind")
    raw = wire.encode_record(kind, **kw)
    frame = wire.encode_frame(raw)
    items, stats, _ = wire.iter_stream(frame)
    assert stats.records == 1 and stats.corrupted == 0
    rec = items[0].record
    assert rec.raw == raw
    assert (rec.kind, rec.level, rec.module, rec.event_id, rec.sequence) == (
        kind, kw["level"], kw["module"], kw["event_id"], kw["sequence"])
    assert rec.timestamp == kw["timestamp"] and rec.context == kw["context"] and rec.core == kw["core"]
    assert rec.truncated == kw["truncated"] and rec.interrupt == kw["interrupt"]
    assert rec.signature == "".join(c for c, _ in kw["args"])
    for (c, v), a in zip(kw["args"], rec.args):
        if c == "s":
            assert a.value == v
        else:
            assert same_value(c, v, a.value)


@SETTINGS
@given(st.binary(max_size=1200))
def test_cobs_round_trip(data):
    enc = wire.cobs_encode(data)
    assert 0 not in enc
    assert len(enc) <= len(data) + len(data) // 254 + 1
    assert wire.cobs_decode(enc) == data


@SETTINGS
@given(u64, i64)
def test_leb_zigzag_round_trip(u, i):
    e = wire.encode_uleb128(u)
    assert wire.read_uleb128(e, 0, len(e)) == (u, len(e))
    assert wire.zigzag_decode(wire.zigzag_encode(i)) == i


def valid_payload(frame: bytes) -> bool:
    """Independent check: COBS-decoded frame ends in the zlib CRC of what precedes it."""
    payload = wire.cobs_decode(frame)
    return len(payload) >= 20 and zlib.crc32(payload[:-4]) == struct.unpack("<I", payload[-4:])[0]


@SETTINGS
@given(st.lists(record_kw, min_size=1, max_size=8), st.data())
def test_corruption_never_crashes_or_yields_bad_crc(records, data):
    raws = []
    for kw in records:
        kind = kw.pop("kind")
        raws.append(wire.encode_record(kind, **kw))
    stream = bytearray(wire.CAPTURE_MAGIC + b"".join(wire.encode_frame(r) for r in raws))
    n_mut = data.draw(st.integers(1, 8))
    for _ in range(n_mut):
        op = data.draw(st.sampled_from(["flip", "insert", "delete", "zero"]))
        pos = data.draw(st.integers(0, len(stream)))
        if op == "flip" and pos < len(stream):
            stream[pos] ^= data.draw(st.integers(1, 255))
        elif op == "insert":
            stream[pos:pos] = data.draw(st.binary(min_size=1, max_size=8))
        elif op == "delete" and pos < len(stream):
            del stream[pos : pos + data.draw(st.integers(1, 8))]
        elif op == "zero" and pos < len(stream):
            stream[pos] = 0
    items, stats, _ = wire.iter_stream(bytes(stream))
    for item in items:
        if item.record is not None:
            assert valid_payload(item.raw)
            assert item.record.raw in raws  # CRC-32 accidental collision odds: 2^-32
    assert stats.records + stats.corrupted == stats.frames
    # the full pipeline must not raise anything but its own error type
    try:
        cap = load_capture(bytes(stream))
    except CaptureError:
        return
    for e in cap.entries:
        render(e, None)
    analyse(cap, None)
    to_chrome(cap, None)


@SETTINGS
@given(st.binary(max_size=600))
def test_arbitrary_bytes_pipeline(data):
    try:
        cap = load_capture(data)
    except CaptureError:
        return
    analyse(cap, None)


@SETTINGS
@given(st.lists(st.integers(0, 40), min_size=1, max_size=60, unique=True), st.integers(0, 6),
       st.randoms(use_true_random=False))
def test_gap_model(present, window, rnd):
    """Reordering is absorbed when at most `window` larger values precede any value; missing
    values are then reported exactly."""
    present = sorted(present)
    order = sorted(present, key=lambda x: present.index(x) + rnd.uniform(0, window + 0.5))
    worst = max(sum(1 for y in order[: order.index(x)] if y > x) for x in order)
    assume(worst <= window)
    t = SequenceTracker(0, window)
    for s in order:
        t.push(s)
    t.finish()
    missing = {s for g in t.gaps for s in range(g.first_missing, g.last_missing + 1)}
    expected = set(range(present[0], present[-1] + 1)) - set(present)
    assert missing == expected and t.duplicates == 0 and t.late == 0
    assert t.max_reorder <= max(present) - min(present)


@SETTINGS
@given(st.binary(max_size=400))
def test_crash_parser_robust(data):
    recs, _ = crash.scan_binary(b"CLCR" + data)
    for r in recs:
        crash.format_report(r, None, None, [])
    crash.load_crashes(data)


@SETTINGS
@given(st.data())
def test_crash_record_mutations(data):
    rec = bytearray(crash_record(3, 1, 1, tlvs=[(1, struct.pack("<BQ", 15, 0x08000101)),
                                                (11, b"note"), (7, b"\x00" * 8 + b"\x01\x02\x03\x04")]))
    for _ in range(data.draw(st.integers(1, 4))):
        pos = data.draw(st.integers(0, len(rec) - 1))
        rec[pos] = data.draw(st.integers(0, 255))
    try:
        r, _ = crash.parse_binary(bytes(rec))
    except crash.CrashError:
        return
    # if it parsed, its CRC really matched
    total = struct.unpack_from("<H", rec, 8)[0]
    assert zlib.crc32(bytes(rec[: total - 4])) == struct.unpack_from("<I", rec, total - 4)[0]
    crash.format_report(r, None, None, [])


@SETTINGS
@given(st.text(max_size=400))
def test_text_dump_parser_robust(text):
    for lines in crash.split_text_dumps("=== CRASH DUMP BEGIN ===\n" + text):
        r = crash.parse_text_dump(lines)
        crash.format_report(r, None, None, [])


@SETTINGS
@given(st.binary(max_size=300))
def test_dictionary_scan_robust(data):
    try:
        scan_entries(b"CLD1" + data)
    except DictionaryError:
        pass


@SETTINGS
@given(st.data())
def test_elf_reader_robust(data):
    elf = bytearray(build_elf([("clio_dict", 1, dictionary_blob(ALL_SITES[:3]))],
                              build_id=b"\x01" * 20, is64=data.draw(st.booleans())))
    for _ in range(data.draw(st.integers(1, 6))):
        pos = data.draw(st.integers(0, len(elf) - 1))
        elf[pos] = data.draw(st.integers(0, 255))
    cut = data.draw(st.integers(0, len(elf)))
    try:
        e = ElfFile(bytes(elf[:cut]) if data.draw(st.booleans()) else bytes(elf))
        sec = e.section("clio_dict")
        if sec is not None:
            scan_entries(e.section_data(sec))
        e.build_id()
    except (ElfError, DictionaryError):
        pass
