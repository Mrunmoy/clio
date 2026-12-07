# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Wire primitives and record parsing against published vectors and hand-built bytes."""

import struct

import pytest

from clio_tools import wire
from clio_tools.wire import (
    FrameDecoder,
    WireError,
    cobs_decode,
    cobs_encode,
    crc32,
    encode_frame,
    encode_record,
    parse_record,
    read_uleb128,
)

# Published COBS examples (Cheshire & Baker; Wikipedia table), delimiter excluded.
COBS_VECTORS = [
    (b"\x00", b"\x01\x01"),
    (b"\x00\x00", b"\x01\x01\x01"),
    (b"\x00\x11\x00", b"\x01\x02\x11\x01"),
    (b"\x11\x22\x00\x33", b"\x03\x11\x22\x02\x33"),
    (b"\x11\x22\x33\x44", b"\x05\x11\x22\x33\x44"),
    (b"\x11\x00\x00\x00", b"\x02\x11\x01\x01\x01"),
    (bytes(range(1, 255)), b"\xff" + bytes(range(1, 255))),
    (bytes(range(0, 255)), b"\x01\xff" + bytes(range(1, 255))),
    (bytes(range(1, 256)), b"\xff" + bytes(range(1, 255)) + b"\x02\xff"),
    (bytes(range(2, 256)) + b"\x00", b"\xff" + bytes(range(2, 256)) + b"\x01\x01"),
    (bytes(range(3, 256)) + b"\x00\x01", b"\xfe" + bytes(range(3, 256)) + b"\x02\x01"),
]


@pytest.mark.parametrize("raw,enc", COBS_VECTORS)
def test_cobs_vectors(raw, enc):
    assert cobs_encode(raw) == enc
    assert cobs_decode(enc) == raw


@pytest.mark.parametrize("bad", [b"\x05\x11\x22", b"\x02\x00", b"\x00", b"\x03\x11\x00"])
def test_cobs_rejects_malformed(bad):
    with pytest.raises(WireError):
        cobs_decode(bad)


def test_crc32_check_value():
    assert crc32(b"123456789") == 0xCBF43926


@pytest.mark.parametrize("value,enc", [
    (0, b"\x00"), (127, b"\x7f"), (128, b"\x80\x01"), (624485, b"\xe5\x8e\x26"),
    ((1 << 64) - 1, b"\xff" * 9 + b"\x01"), (1 << 63, b"\x80" * 9 + b"\x01"),
])
def test_uleb128_vectors(value, enc):
    assert wire.encode_uleb128(value) == enc
    assert read_uleb128(enc, 0, len(enc)) == (value, len(enc))


@pytest.mark.parametrize("bad,why", [
    (b"\xff" * 9 + b"\x02", "exceeds 64 bits"),
    (b"\xff" * 10 + b"\x00", "exceeds 64 bits"),
    (b"\x80\x80", "truncated"),
    (b"", "truncated"),
])
def test_uleb128_rejects(bad, why):
    with pytest.raises(WireError, match=why):
        read_uleb128(bad, 0, len(bad))


def test_uleb128_non_minimal_accepted():
    # The spec bounds length (10 bytes) but does not require minimal encodings.
    assert read_uleb128(b"\x80\x00", 0, 2) == (0, 2)


@pytest.mark.parametrize("v,z", [(0, 0), (-1, 1), (1, 2), (-2, 3), (2, 4),
                                 (-(1 << 63), (1 << 64) - 1), ((1 << 63) - 1, (1 << 64) - 2)])
def test_zigzag(v, z):
    assert wire.zigzag_encode(v) == z
    assert wire.zigzag_decode(z) == v


def hand_record():
    """A log record built byte by byte from the spec table, not with the encoder."""
    body = bytearray()
    body += struct.pack("<QB", 0x1122334455, 3)  # timestamp + domain
    body += struct.pack("<I", 7)  # context
    body += b"\x02"  # core
    body += b"\x02\xac\x02"  # u 300
    body += b"\x03\x03"  # i -2
    body += b"\x06\x02hi"  # s "hi"
    body += b"\x01\x01"  # b true
    body += b"\x04" + struct.pack("<f", 1.5)
    body += b"\x05" + struct.pack("<d", -0.25)
    body += b"\x07\x03\x00\xff\x10"  # B
    body += b"\x08\x05"  # e -3
    body += b"\x09\x80\x80\x80\x80\x08"  # p 0x80000000
    body += b"\x0a\x41"  # c 'A'
    header = struct.pack("<BBBBHHII", 1, 0x1F, 5, 10, 0xBEEF, len(body), 0xDEADBEEF, 41)
    return header + bytes(body)


def test_parse_hand_built_record():
    rec, n = parse_record(hand_record())
    assert n == len(hand_record())
    assert (rec.kind, rec.level, rec.module, rec.event_id, rec.sequence) == (1, 5, 0xBEEF, 0xDEADBEEF, 41)
    assert (rec.timestamp, rec.clock_domain, rec.context, rec.core) == (0x1122334455, 3, 7, 2)
    assert rec.truncated and rec.interrupt
    assert rec.signature == "uisbfdBepc"
    assert [a.value for a in rec.args] == [300, -2, "hi", True, 1.5, -0.25, b"\x00\xff\x10", -3,
                                           0x80000000, 0x41]
    assert rec.trailing == 0 and rec.issues == []


def test_encoder_matches_hand_built():
    enc = encode_record(1, level=5, module=0xBEEF, event_id=0xDEADBEEF, sequence=41,
                        timestamp=0x1122334455, clock_domain=3, context=7, core=2,
                        truncated=True, interrupt=True,
                        args=[("u", 300), ("i", -2), ("s", "hi"), ("b", True), ("f", 1.5),
                              ("d", -0.25), ("B", b"\x00\xff\x10"), ("e", -3), ("p", 0x80000000),
                              ("c", 0x41)])
    assert enc == hand_record()


def test_reserved_flag_bits_ignored():
    r = bytearray(hand_record())
    r[1] |= 0xE0
    rec, _ = parse_record(bytes(r))
    assert rec.timestamp == 0x1122334455


@pytest.mark.parametrize("mutate,msg", [
    (lambda r: r[:15], "shorter than 16"),
    (lambda r: bytes([0]) + r[1:], "invalid record kind 0"),
    (lambda r: bytes([10]) + r[1:], "invalid record kind 10"),
    (lambda r: r[:6] + struct.pack("<H", len(r)) + r[8:], "exceeds input"),
    (lambda r: r + b"\x00", "after record end"),
    (lambda r: r[:3] + bytes([11]) + r[4:], "argument area ends"),
])
def test_record_rejections(mutate, msg):
    with pytest.raises(WireError, match=msg):
        parse_record(mutate(hand_record()))


def test_optional_field_must_fit_body():
    rec = struct.pack("<BBBBHHII", 1, 0x01, 2, 0, 0, 5, 0, 0) + b"\x00" * 5
    with pytest.raises(WireError, match="timestamp field exceeds body"):
        parse_record(rec)
    rec = struct.pack("<BBBBHHII", 1, 0x02, 2, 0, 0, 3, 0, 0) + b"\x00" * 3
    with pytest.raises(WireError, match="context field exceeds body"):
        parse_record(rec)
    rec = struct.pack("<BBBBHHII", 1, 0x04, 2, 0, 0, 0, 0, 0)
    with pytest.raises(WireError, match="core field exceeds body"):
        parse_record(rec)


@pytest.mark.parametrize("args,msg", [
    (b"\x0b\x00", "unknown argument tag"),
    (b"\x00", "unknown argument tag"),
    (b"\x01\x02", "bool value not 0 or 1"),
    (b"\x06\x05ab", "exceeds record"),
    (b"\x04\x00\x00", "truncated float"),
    (b"\x05\x00", "truncated double"),
    (b"\x02\x80", "truncated ULEB128"),
    (b"\x0a", "truncated char"),
    (b"\x01", "truncated bool"),
])
def test_argument_rejections(args, msg):
    rec = struct.pack("<BBBBHHII", 1, 0, 2, 1, 0, len(args), 0, 0) + args
    with pytest.raises(WireError, match=msg):
        parse_record(rec)


def test_trailing_bytes_reported_not_rejected():
    rec = struct.pack("<BBBBHHII", 1, 0, 2, 1, 0, 4, 0, 0) + b"\x02\x05\xaa\xbb"
    r, _ = parse_record(rec)
    assert r.trailing == 2
    assert "trailing" in r.issues[0]


def test_frame_roundtrip_and_crc():
    rec = hand_record()
    frame = encode_frame(rec)
    assert frame.endswith(b"\x00") and b"\x00" not in frame[:-1]
    assert wire.parse_frame_payload(cobs_decode(frame[:-1])).raw == rec
    payload = bytearray(cobs_decode(frame[:-1]))
    payload[20] ^= 0x01
    with pytest.raises(WireError, match="CRC mismatch"):
        wire.parse_frame_payload(bytes(payload))


def test_decoder_resyncs_after_garbage_and_corruption():
    good = [encode_frame(encode_record(1, sequence=i, args=[("u", i)])) for i in range(5)]
    corrupt = bytearray(good[2])
    corrupt[5] ^= 0x40
    stream = b"\x13\x37garbage\x00" + good[0] + good[1] + bytes(corrupt) + good[3] + b"\x00\x00" + good[4]
    dec = FrameDecoder()
    items = list(dec.feed(stream))
    dec.finish()
    recs = [i.record.sequence for i in items if i.record]
    assert recs == [0, 1, 3, 4]
    assert dec.stats.corrupted == 2 and dec.stats.empty_frames == 2
    assert dec.stats.records == 4


def test_decoder_byte_by_byte_equals_bulk():
    frames = b"".join(encode_frame(encode_record(2, sequence=i, args=[("s", "x" * i)]))
                      for i in range(40))
    dec = FrameDecoder()
    seqs = []
    for b in frames:
        seqs += [i.record.sequence for i in dec.feed(bytes([b])) if i.record]
    assert seqs == list(range(40))


def test_incomplete_tail_counted():
    data = wire.CAPTURE_MAGIC + encode_frame(encode_record(1)) + encode_frame(encode_record(1))[:-3]
    items, stats, is_cap = wire.iter_stream(data)
    assert is_cap and stats.records == 1 and stats.incomplete_tail > 0


def test_oversized_frame_is_bounded():
    dec = FrameDecoder(max_frame=64)
    items = list(dec.feed(b"\x01" * 1000 + b"\x00" + encode_frame(encode_record(1, sequence=9))))
    assert items[0].error == "frame exceeds maximum size"
    assert items[1].record.sequence == 9
