# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Clio record format v1 decoder (pure standard library).

Written from docs/EVENT_FORMAT.md only, as an independent model of the device encoder.
Every parser here takes bytes and either returns a fully validated value or raises
WireError; it never reads outside the input and never loops more than len(input) times.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field
from typing import Iterator, List, Optional, Tuple

HEADER_SIZE = 16
CAPTURE_MAGIC = b"CLIOCAP1"
U64_MAX = (1 << 64) - 1

KIND_LOG = 1
KIND_EVENT = 2
KIND_TEXT = 3
KIND_TRACE = 4
KIND_METRIC = 5
KIND_LOSS = 6
KIND_SESSION = 7
KIND_CRASH = 8
KIND_PROFILE = 9

KIND_NAMES = {
    1: "log",
    2: "event",
    3: "text",
    4: "trace",
    5: "metric",
    6: "loss",
    7: "session",
    8: "crash",
    9: "profile",
}

LEVEL_NAMES = [
    "TRACE",
    "DEBUG",
    "INFO",
    "NOTICE",
    "WARNING",
    "ERROR",
    "CRITICAL",
    "ALERT",
    "EMERGENCY",
]

FLAG_TIMESTAMP = 0x01
FLAG_CONTEXT = 0x02
FLAG_CORE = 0x04
FLAG_TRUNCATED = 0x08
FLAG_INTERRUPT = 0x10

TAG_BOOL = 0x01
TAG_UNSIGNED = 0x02
TAG_SIGNED = 0x03
TAG_FLOAT = 0x04
TAG_DOUBLE = 0x05
TAG_STRING = 0x06
TAG_BYTES = 0x07
TAG_ENUM = 0x08
TAG_POINTER = 0x09
TAG_CHAR = 0x0A

TAG_TO_CHAR = {
    TAG_BOOL: "b",
    TAG_UNSIGNED: "u",
    TAG_SIGNED: "i",
    TAG_FLOAT: "f",
    TAG_DOUBLE: "d",
    TAG_STRING: "s",
    TAG_BYTES: "B",
    TAG_ENUM: "e",
    TAG_POINTER: "p",
    TAG_CHAR: "c",
}
CHAR_TO_TAG = {v: k for k, v in TAG_TO_CHAR.items()}

LOSS_COUNTER_NAMES = {
    1: "ring_dropped_no_space",
    2: "ring_dropped_too_large",
    3: "logger_dropped",
    4: "truncated",
    5: "sink_dropped",
    6: "sink_failed",
    7: "aborted_reservations",
    8: "abandoned_reservations",
}
COUNTER_SATURATED = 0xFFFFFFFF


class WireError(ValueError):
    """Malformed input. `offset` is relative to the parsed buffer when known."""

    def __init__(self, message: str, offset: Optional[int] = None):
        super().__init__(message if offset is None else f"{message} (offset {offset})")
        self.offset = offset


def level_name(level: int) -> str:
    return LEVEL_NAMES[level] if 0 <= level < len(LEVEL_NAMES) else f"LEVEL{level}"


def kind_name(kind: int) -> str:
    return KIND_NAMES.get(kind, f"kind{kind}")


# --- primitive codecs -----------------------------------------------------------------------


def read_uleb128(buf: bytes, pos: int, end: int) -> Tuple[int, int]:
    """Decode ULEB128 at buf[pos:end]. At most 10 bytes; value must fit 64 bits."""
    value = 0
    shift = 0
    for i in range(10):
        if pos + i >= end:
            raise WireError("truncated ULEB128", pos)
        byte = buf[pos + i]
        if i == 9 and byte > 0x01:
            # 9*7 = 63 bits consumed; the tenth byte may contribute only bit 63 and must end.
            raise WireError("ULEB128 exceeds 64 bits", pos)
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, pos + i + 1
    raise WireError("ULEB128 longer than 10 bytes", pos)


def encode_uleb128(value: int) -> bytes:
    if value < 0 or value > U64_MAX:
        raise ValueError("ULEB128 value out of range")
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def zigzag_decode(n: int) -> int:
    return (n >> 1) ^ -(n & 1)


def zigzag_encode(v: int) -> int:
    if v < -(1 << 63) or v >= (1 << 63):
        raise ValueError("signed value out of int64 range")
    return ((v << 1) ^ (v >> 63)) & U64_MAX


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def cobs_encode(data: bytes) -> bytes:
    out = bytearray()
    block = bytearray()
    after_full = False  # the previous block was a 254-byte block with no implied zero
    for byte in data:
        after_full = False
        if byte == 0:
            out.append(len(block) + 1)
            out += block
            block.clear()
        else:
            block.append(byte)
            if len(block) == 254:
                out.append(255)
                out += block
                block.clear()
                after_full = True
    if not after_full:
        out.append(len(block) + 1)
        out += block
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    """Decode one COBS block (without the 0x00 delimiter)."""
    out = bytearray()
    pos = 0
    n = len(data)
    while pos < n:
        code = data[pos]
        if code == 0:
            raise WireError("zero byte inside COBS frame", pos)
        end = pos + code
        if end > n:
            raise WireError("COBS block overruns frame", pos)
        chunk = data[pos + 1 : end]
        if 0 in chunk:
            raise WireError("zero byte inside COBS frame", pos)
        out += chunk
        pos = end
        if code != 0xFF and pos < n:
            out.append(0)
    return bytes(out)


# --- records --------------------------------------------------------------------------------


@dataclass
class Arg:
    tag: int
    value: object

    @property
    def char(self) -> str:
        return TAG_TO_CHAR[self.tag]


@dataclass
class Record:
    kind: int
    flags: int
    level: int
    module: int
    event_id: int
    sequence: int
    args: List[Arg]
    timestamp: Optional[int] = None
    clock_domain: Optional[int] = None
    context: Optional[int] = None
    core: Optional[int] = None
    trailing: int = 0  # bytes between the last argument and the end of the body
    raw: bytes = b""
    issues: List[str] = field(default_factory=list)

    @property
    def truncated(self) -> bool:
        return bool(self.flags & FLAG_TRUNCATED)

    @property
    def interrupt(self) -> bool:
        return bool(self.flags & FLAG_INTERRUPT)

    @property
    def signature(self) -> str:
        return "".join(a.char for a in self.args)

    @property
    def kind_name(self) -> str:
        return kind_name(self.kind)

    @property
    def level_name(self) -> str:
        return level_name(self.level)


def parse_args(buf: bytes, pos: int, end: int, argc: int) -> Tuple[List[Arg], int]:
    args: List[Arg] = []
    for _ in range(argc):
        if pos >= end:
            raise WireError("argument area ends before argc arguments", pos)
        tag = buf[pos]
        pos += 1
        if tag == TAG_BOOL:
            if pos >= end:
                raise WireError("truncated bool", pos)
            if buf[pos] > 1:
                raise WireError("bool value not 0 or 1", pos)
            value: object = bool(buf[pos])
            pos += 1
        elif tag in (TAG_UNSIGNED, TAG_POINTER):
            value, pos = read_uleb128(buf, pos, end)
        elif tag in (TAG_SIGNED, TAG_ENUM):
            raw, pos = read_uleb128(buf, pos, end)
            value = zigzag_decode(raw)
        elif tag == TAG_FLOAT:
            if pos + 4 > end:
                raise WireError("truncated float", pos)
            value = struct.unpack_from("<f", buf, pos)[0]
            pos += 4
        elif tag == TAG_DOUBLE:
            if pos + 8 > end:
                raise WireError("truncated double", pos)
            value = struct.unpack_from("<d", buf, pos)[0]
            pos += 8
        elif tag in (TAG_STRING, TAG_BYTES):
            length, pos = read_uleb128(buf, pos, end)
            if length > end - pos:
                raise WireError("string/bytes length exceeds record", pos)
            data = bytes(buf[pos : pos + length])
            pos += length
            value = data.decode("utf-8", errors="replace") if tag == TAG_STRING else data
        elif tag == TAG_CHAR:
            if pos >= end:
                raise WireError("truncated char", pos)
            value = buf[pos]
            pos += 1
        else:
            raise WireError(f"unknown argument tag 0x{tag:02x}", pos - 1)
        args.append(Arg(tag, value))
    return args, pos


def parse_record(buf: bytes, *, exact: bool = True) -> Tuple[Record, int]:
    """Parse one record at the start of `buf`.

    Returns (record, consumed). With exact=True the record must span the whole buffer.
    """
    if len(buf) < HEADER_SIZE:
        raise WireError("record shorter than 16-byte header", 0)
    kind, flags, level, argc, module, body_len, event_id, sequence = struct.unpack_from(
        "<BBBBHHII", buf, 0
    )
    if kind not in KIND_NAMES:
        raise WireError(f"invalid record kind {kind}", 0)
    end = HEADER_SIZE + body_len
    if end > len(buf):
        raise WireError(f"body_len {body_len} exceeds input ({len(buf) - HEADER_SIZE})", 6)
    if exact and end != len(buf):
        raise WireError(f"{len(buf) - end} bytes after record end", end)
    pos = HEADER_SIZE
    rec = Record(kind, flags, level, module, event_id, sequence, [])
    if flags & FLAG_TIMESTAMP:
        if pos + 9 > end:
            raise WireError("timestamp field exceeds body", pos)
        rec.timestamp, rec.clock_domain = struct.unpack_from("<QB", buf, pos)
        pos += 9
    if flags & FLAG_CONTEXT:
        if pos + 4 > end:
            raise WireError("context field exceeds body", pos)
        (rec.context,) = struct.unpack_from("<I", buf, pos)
        pos += 4
    if flags & FLAG_CORE:
        if pos + 1 > end:
            raise WireError("core field exceeds body", pos)
        rec.core = buf[pos]
        pos += 1
    rec.args, pos = parse_args(buf, pos, end, argc)
    rec.trailing = end - pos
    if rec.trailing:
        rec.issues.append(f"{rec.trailing} trailing bytes after last argument")
    if level >= len(LEVEL_NAMES):
        rec.issues.append(f"level {level} out of range")
    rec.raw = bytes(buf[:end])
    return rec, end


def parse_frame_payload(payload: bytes) -> Record:
    """Validate CRC and parse a COBS-decoded frame payload (record || crc32)."""
    if len(payload) < HEADER_SIZE + 4:
        raise WireError(f"frame payload too short ({len(payload)} bytes)")
    body, crc_bytes = payload[:-4], payload[-4:]
    (crc,) = struct.unpack("<I", crc_bytes)
    if crc32(body) != crc:
        raise WireError("CRC mismatch")
    rec, _ = parse_record(body, exact=True)
    return rec


# --- streams --------------------------------------------------------------------------------


@dataclass
class StreamItem:
    """One element of a decoded stream: a valid record or a rejected frame."""

    offset: int
    record: Optional[Record] = None
    error: Optional[str] = None
    raw: bytes = b""


@dataclass
class StreamStats:
    frames: int = 0
    records: int = 0
    corrupted: int = 0
    crc_errors: int = 0
    cobs_errors: int = 0
    malformed: int = 0
    empty_frames: int = 0
    incomplete_tail: int = 0  # bytes after the last delimiter
    errors: List[Tuple[int, str]] = field(default_factory=list)

    def as_dict(self) -> dict:
        return {
            "frames": self.frames,
            "records": self.records,
            "corrupted": self.corrupted,
            "crc_errors": self.crc_errors,
            "cobs_errors": self.cobs_errors,
            "malformed": self.malformed,
            "empty_frames": self.empty_frames,
            "incomplete_tail_bytes": self.incomplete_tail,
        }


def decode_frame(frame: bytes, stats: Optional[StreamStats] = None) -> Record:
    """Decode a single frame (without delimiter). Updates stats if given."""
    try:
        payload = cobs_decode(frame)
    except WireError:
        if stats:
            stats.cobs_errors += 1
        raise
    try:
        return parse_frame_payload(payload)
    except WireError as exc:
        if stats:
            if "CRC" in str(exc):
                stats.crc_errors += 1
            else:
                stats.malformed += 1
        raise


class FrameDecoder:
    """Incremental frame decoder: feed bytes, get StreamItems. Resyncs at every 0x00."""

    def __init__(self, max_frame: int = 1 << 20):
        self.stats = StreamStats()
        self._buf = bytearray()
        self._offset = 0  # stream offset of _buf[0]
        self._max_frame = max_frame
        self._overflow = False
        self._overflow_len = 0

    def feed(self, data: bytes) -> Iterator[StreamItem]:
        start = 0
        while True:
            idx = data.find(b"\x00", start)
            if idx < 0:
                self._append(data[start:])
                return
            self._append(data[start:idx])
            item = self._finish_frame()
            if item is not None:
                yield item
            self._offset += 1  # delimiter
            start = idx + 1

    def _append(self, chunk: bytes) -> None:
        if self._overflow:
            self._offset += len(chunk)
            self._overflow_len += len(chunk)
            return
        self._buf += chunk
        if len(self._buf) > self._max_frame:
            self._overflow = True
            self._overflow_len = len(self._buf)
            self._offset += len(self._buf)
            self._buf.clear()

    def _finish_frame(self) -> Optional[StreamItem]:
        frame = bytes(self._buf)
        offset = self._offset
        self._offset += len(frame)
        self._buf.clear()
        if self._overflow:
            self._overflow = False
            self._overflow_len = 0
            self.stats.frames += 1
            self.stats.corrupted += 1
            self.stats.malformed += 1
            self.stats.errors.append((offset, "frame exceeds maximum size"))
            return StreamItem(offset, error="frame exceeds maximum size")
        if not frame:
            self.stats.empty_frames += 1
            return None
        self.stats.frames += 1
        try:
            rec = decode_frame(frame, self.stats)
        except WireError as exc:
            self.stats.corrupted += 1
            self.stats.errors.append((offset, str(exc)))
            return StreamItem(offset, error=str(exc), raw=frame)
        self.stats.records += 1
        return StreamItem(offset, record=rec, raw=frame)

    def finish(self) -> None:
        """Call at end of input: bytes after the last delimiter are an incomplete frame."""
        if self._buf or self._overflow:
            self.stats.incomplete_tail += self._overflow_len if self._overflow else len(self._buf)
            self._buf.clear()
            self._overflow = False
            self._overflow_len = 0

    @property
    def pending(self) -> int:
        return self._overflow_len if self._overflow else len(self._buf)


def iter_stream(data: bytes) -> Tuple[List[StreamItem], StreamStats, bool]:
    """Decode a capture file or a raw framed stream.

    Returns (items, stats, is_capture). A "CLIOCAP1" prefix selects capture mode.
    """
    is_capture = data.startswith(CAPTURE_MAGIC)
    body = data[len(CAPTURE_MAGIC) :] if is_capture else data
    dec = FrameDecoder()
    base = len(CAPTURE_MAGIC) if is_capture else 0
    items = []
    for item in dec.feed(body):
        item.offset += base
        items.append(item)
    dec.finish()
    return items, dec.stats, is_capture


# --- encoders (used by the test encoder and by fuzz seeds) -----------------------------------


def encode_arg(char: str, value) -> bytes:
    tag = CHAR_TO_TAG[char]
    out = bytes([tag])
    if char == "b":
        return out + bytes([1 if value else 0])
    if char in "up":
        return out + encode_uleb128(int(value))
    if char in "ie":
        return out + encode_uleb128(zigzag_encode(int(value)))
    if char == "f":
        return out + struct.pack("<f", value)
    if char == "d":
        return out + struct.pack("<d", value)
    if char in "sB":
        data = value.encode("utf-8") if isinstance(value, str) else bytes(value)
        return out + encode_uleb128(len(data)) + data
    if char == "c":
        return out + bytes([value if isinstance(value, int) else ord(value)])
    raise ValueError(char)


def encode_record(
    kind: int,
    *,
    level: int = 2,
    module: int = 0,
    event_id: int = 0,
    sequence: int = 0,
    args=(),
    timestamp: Optional[int] = None,
    clock_domain: int = 0,
    context: Optional[int] = None,
    core: Optional[int] = None,
    truncated: bool = False,
    interrupt: bool = False,
    extra_flags: int = 0,
) -> bytes:
    """args: iterable of (char, value)."""
    flags = extra_flags
    opt = bytearray()
    if timestamp is not None:
        flags |= FLAG_TIMESTAMP
        opt += struct.pack("<QB", timestamp, clock_domain)
    if context is not None:
        flags |= FLAG_CONTEXT
        opt += struct.pack("<I", context)
    if core is not None:
        flags |= FLAG_CORE
        opt.append(core)
    if truncated:
        flags |= FLAG_TRUNCATED
    if interrupt:
        flags |= FLAG_INTERRUPT
    args = list(args)
    argbytes = b"".join(encode_arg(c, v) for c, v in args)
    body = bytes(opt) + argbytes
    if len(body) > 0xFFFF:
        raise ValueError("record body too large")
    header = struct.pack(
        "<BBBBHHII", kind, flags, level, len(args), module, len(body), event_id, sequence
    )
    return header + body


def encode_frame(record: bytes) -> bytes:
    return cobs_encode(record + struct.pack("<I", crc32(record))) + b"\x00"
