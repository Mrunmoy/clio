# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Capture model: sessions, clock domains, sequence-gap tracking and timestamp conversion.

Shared by decode, trace, metrics and analyse. Pure standard library.
"""

from __future__ import annotations

import datetime as _dt
import heapq
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from .dictionary import Dictionary
from .wire import (
    KIND_SESSION,
    Record,
    StreamStats,
    TAG_BYTES,
    TAG_UNSIGNED,
    iter_stream,
)

CLOCK_KIND_NAMES = {0: "raw_counter", 1: "monotonic", 2: "realtime_unix"}
SYNC_NAMES = {0: "unsynchronised", 1: "synchronised", 2: "holdover", 3: "unknown"}
UNCERTAINTY_UNKNOWN = 0xFFFFFFFF


class CaptureError(ValueError):
    pass


@dataclass
class ClockDomain:
    id: int
    kind: int
    sync: int
    counter_bits: int
    frequency_hz: int
    uncertainty_ns: int

    def describe(self) -> str:
        unc = "unknown" if self.uncertainty_ns == UNCERTAINTY_UNKNOWN else f"{self.uncertainty_ns} ns"
        freq = f"{self.frequency_hz} Hz" if self.frequency_hz else "unknown frequency"
        return (
            f"domain {self.id}: {CLOCK_KIND_NAMES.get(self.kind, self.kind)}, "
            f"{SYNC_NAMES.get(self.sync, self.sync)}, {self.counter_bits}-bit, {freq}, "
            f"uncertainty {unc}"
        )

    def to_json(self) -> dict:
        return {
            "id": self.id,
            "clock_kind": CLOCK_KIND_NAMES.get(self.kind, self.kind),
            "sync_state": SYNC_NAMES.get(self.sync, self.sync),
            "counter_bits": self.counter_bits,
            "frequency_hz": self.frequency_hz,
            "uncertainty_ns": None if self.uncertainty_ns == UNCERTAINTY_UNKNOWN else self.uncertainty_ns,
        }


@dataclass
class Session:
    index: int
    format_version: int
    build_id: bytes
    boot_id: int
    domains: Dict[int, ClockDomain]
    offset: int

    def to_json(self) -> dict:
        return {
            "index": self.index,
            "format_version": self.format_version,
            "build_id": self.build_id.hex(),
            "boot_id": self.boot_id,
            "clock_domains": [d.to_json() for d in self.domains.values()],
        }


def parse_session(rec: Record, index: int, offset: int) -> Session:
    a = rec.args
    if len(a) < 3 or (len(a) - 3) % 6:
        raise CaptureError(f"session record has {len(a)} arguments (expected 3 + 6*n)")
    if a[0].tag != TAG_UNSIGNED or a[1].tag != TAG_BYTES or a[2].tag != TAG_UNSIGNED:
        raise CaptureError(f"session record signature {rec.signature!r} (expected 'uBu' + 'uuuuuu'*n)")
    domains = {}
    for i in range(3, len(a), 6):
        group = a[i : i + 6]
        if any(x.tag != TAG_UNSIGNED for x in group):
            raise CaptureError("session clock domain arguments must be unsigned")
        did, kind, sync, bits, freq, unc = (int(x.value) for x in group)
        if not 1 <= bits <= 64:
            raise CaptureError(f"clock domain {did}: counter_bits {bits} out of range")
        domains[did] = ClockDomain(did, kind, sync, bits, freq, unc)
    return Session(index, int(a[0].value), bytes(a[1].value), int(a[2].value), domains, offset)


@dataclass
class Gap:
    session: int
    first_missing: int  # unwrapped sequence numbers
    last_missing: int

    @property
    def count(self) -> int:
        return self.last_missing - self.first_missing + 1


class SequenceTracker:
    """Gap detection for one stream with a bounded reorder window.

    Sequence numbers wrap modulo 2^32; they are unwrapped relative to the highest seen value.
    A record is held until `window` later records have arrived; then any hole below it is
    declared missing. Records that arrive after their slot was declared missing are counted as
    late (and the gap is reduced), duplicates are counted separately.
    """

    def __init__(self, session: int, window: int = 64):
        self.session = session
        self.window = max(0, window)
        self._heap: List[int] = []
        self._pending = set()
        self._highest: Optional[int] = None
        self._next: Optional[int] = None
        self.gaps: List[Gap] = []
        self.duplicates = 0
        self.late = 0
        self.max_reorder = 0

    def _unwrap(self, seq: int) -> int:
        if self._highest is None:
            return seq
        delta = (seq - (self._highest & 0xFFFFFFFF)) & 0xFFFFFFFF
        if delta >= 0x80000000:
            delta -= 1 << 32
        return self._highest + delta

    def push(self, seq: int) -> None:
        u = self._unwrap(seq)
        if self._highest is None or u > self._highest:
            self._highest = u
        else:
            self.max_reorder = max(self.max_reorder, self._highest - u)
        if u in self._pending:
            self.duplicates += 1
            return
        if self._next is not None and u < self._next:
            if self._remove_from_gaps(u):
                self.late += 1
            else:
                self.duplicates += 1
            return
        heapq.heappush(self._heap, u)
        self._pending.add(u)
        while len(self._heap) > self.window:
            self._process(heapq.heappop(self._heap))

    def _remove_from_gaps(self, u: int) -> bool:
        for i, g in enumerate(self.gaps):
            if g.first_missing <= u <= g.last_missing:
                parts = []
                if g.first_missing <= u - 1:
                    parts.append(Gap(g.session, g.first_missing, u - 1))
                if u + 1 <= g.last_missing:
                    parts.append(Gap(g.session, u + 1, g.last_missing))
                self.gaps[i : i + 1] = parts
                return True
        return False

    def _process(self, u: int) -> None:
        self._pending.discard(u)
        if self._next is not None and u > self._next:
            self.gaps.append(Gap(self.session, self._next, u - 1))
        self._next = u + 1 if self._next is None else max(self._next, u + 1)

    def finish(self) -> None:
        while self._heap:
            self._process(heapq.heappop(self._heap))

    @property
    def missing(self) -> int:
        return sum(g.count for g in self.gaps)


class TimeConverter:
    """Extends narrow counters and converts ticks using session clock-domain metadata only."""

    def __init__(self):
        self._last: Dict[Tuple[int, int, Optional[int]], Tuple[int, int]] = {}
        self.rollovers: Dict[Tuple[int, int], int] = {}
        self.backsteps: List[dict] = []
        self.out_of_range: List[dict] = []

    def extend(self, session: Optional[Session], rec: Record) -> Optional[int]:
        """Return the extended tick count, tracking rollover and non-monotonic steps.

        Keyed per (session, domain, core): different cores may legitimately interleave.
        """
        if rec.timestamp is None:
            return None
        sidx = session.index if session else -1
        dom = session.domains.get(rec.clock_domain) if session else None
        bits = dom.counter_bits if dom else 64
        mask = (1 << bits) - 1
        raw = rec.timestamp
        if raw > mask:
            self.out_of_range.append(
                {"session": sidx, "domain": rec.clock_domain, "sequence": rec.sequence, "ticks": raw,
                 "counter_bits": bits}
            )
            raw &= mask
        key = (sidx, rec.clock_domain, rec.core)
        prev = self._last.get(key)
        if prev is None:
            self._last[key] = (raw, raw)
            return raw
        prev_raw, prev_ext = prev
        if raw >= prev_raw:
            ext = prev_ext + (raw - prev_raw)
        else:
            back = prev_raw - raw
            if bits < 64 and back > (mask >> 1):
                ext = prev_ext + (mask - prev_raw) + raw + 1
                k = (sidx, rec.clock_domain)
                self.rollovers[k] = self.rollovers.get(k, 0) + 1
            else:
                self.backsteps.append(
                    {"session": sidx, "domain": rec.clock_domain, "core": rec.core,
                     "sequence": rec.sequence, "previous_ticks": prev_raw, "ticks": raw}
                )
                # Do not advance the reference past a step backwards.
                return prev_ext - back
        self._last[key] = (raw, ext)
        return ext


def ticks_to_seconds(dom: Optional[ClockDomain], ticks: Optional[int]) -> Optional[float]:
    if dom is None or ticks is None or dom.frequency_hz == 0:
        return None
    return ticks / dom.frequency_hz


def format_time(session: Optional[Session], rec: Record, ext: Optional[int]) -> str:
    if rec.timestamp is None:
        return "-"
    dom = session.domains.get(rec.clock_domain) if session else None
    if dom is None:
        return f"ticks={rec.timestamp}@d{rec.clock_domain}"
    if dom.kind == 2:
        # realtime_unix: nanosecond-scaled ticks since the Unix epoch, per the clock contract.
        ns = ext if ext is not None else rec.timestamp
        sync = "" if dom.sync == 1 else f" ({SYNC_NAMES.get(dom.sync, dom.sync)})"
        try:
            when = _dt.datetime.fromtimestamp(ns // 1_000_000_000, tz=_dt.timezone.utc)
        except (ValueError, OverflowError, OSError):
            return f"ticks={ns}@d{rec.clock_domain} (out-of-range unix time){sync}"
        return f"{when.strftime('%Y-%m-%dT%H:%M:%S')}.{ns % 1_000_000_000:09d}Z{sync}"
    secs = ticks_to_seconds(dom, ext)
    if secs is None:
        return f"ticks={rec.timestamp}@d{rec.clock_domain}"
    return f"{secs:.9f}s@d{rec.clock_domain}"


@dataclass
class Entry:
    """A decoded stream element: a record placed in its session."""

    offset: int
    record: Record
    session: Optional[Session]
    ticks: Optional[int] = None  # extended ticks

    @property
    def seconds(self) -> Optional[float]:
        if self.session is None or self.record.timestamp is None:
            return None
        return ticks_to_seconds(self.session.domains.get(self.record.clock_domain), self.ticks)


@dataclass
class Capture:
    is_capture: bool
    stats: StreamStats
    entries: List[Entry]
    sessions: List[Session]
    gaps: List[Gap]
    duplicates: int
    late: int
    errors: List[Tuple[int, str]]
    time: TimeConverter
    session_errors: List[Tuple[int, str]] = field(default_factory=list)
    trackers: List[SequenceTracker] = field(default_factory=list)


def load_capture(data: bytes, reorder_window: int = 64) -> Capture:
    if len(data) == 0:
        raise CaptureError("input is empty")
    items, stats, is_capture = iter_stream(data)
    if not is_capture and stats.frames == 0 and stats.incomplete_tail:
        raise CaptureError("input contains no frames (no 0x00 delimiter and no CLIOCAP1 header)")
    sessions: List[Session] = []
    entries: List[Entry] = []
    session_errors: List[Tuple[int, str]] = []
    trackers: List[SequenceTracker] = []
    tracker = SequenceTracker(-1, reorder_window)
    trackers.append(tracker)
    current: Optional[Session] = None
    tc = TimeConverter()
    for item in items:
        rec = item.record
        if rec is None:
            continue
        if rec.kind == KIND_SESSION:
            try:
                current = parse_session(rec, len(sessions), item.offset)
                sessions.append(current)
                tracker.finish()
                tracker = SequenceTracker(current.index, reorder_window)
                trackers.append(tracker)
            except CaptureError as exc:
                session_errors.append((item.offset, str(exc)))
        tracker.push(rec.sequence)
        ext = tc.extend(current, rec)
        entries.append(Entry(item.offset, rec, current, ext))
    tracker.finish()
    gaps = [g for t in trackers for g in t.gaps]
    return Capture(
        is_capture,
        stats,
        entries,
        sessions,
        gaps,
        sum(t.duplicates for t in trackers),
        sum(t.late for t in trackers),
        [(i.offset, i.error) for i in items if i.error],
        tc,
        session_errors,
        trackers,
    )


def check_build_id(cap: Capture, dictionary: Dictionary, allow_mismatch: bool) -> List[str]:
    """Compare session build ids with the dictionary's. Returns warnings; raises on mismatch."""
    warnings = []
    if not cap.sessions:
        warnings.append("capture has no session record: no time base and no build-id check")
        return warnings
    for s in cap.sessions:
        if dictionary.build_id is None or not s.build_id:
            warnings.append(
                f"session {s.index}: build id not available on "
                f"{'dictionary' if dictionary.build_id is None else 'device'} side; not verified"
            )
            continue
        if s.build_id != dictionary.build_id:
            msg = (
                f"session {s.index}: build id {s.build_id.hex()} does not match dictionary "
                f"build id {dictionary.build_id.hex()}"
            )
            if not allow_mismatch:
                raise CaptureError(msg + " (use --allow-mismatch to decode anyway)")
            warnings.append(msg + " (--allow-mismatch: rendering may be wrong)")
    return warnings


def read_file(path: str) -> bytes:
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError as exc:
        raise CaptureError(f"{path}: cannot read: {exc.strerror}") from exc
