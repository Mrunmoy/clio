# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Trace export: Chrome Trace Event JSON and Common Trace Format 1.8."""

from __future__ import annotations

import os
import struct
import uuid as _uuid
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

from .dictionary import Dictionary
from .model import Capture, ClockDomain, Entry
from .render import (
    TRACE_OP_SIGNATURES,
    TRACE_OPS,
    format_value,
    json_value,
    module_label,
    render,
)
from .wire import KIND_EVENT, KIND_LOG, KIND_METRIC, KIND_PROFILE, KIND_TEXT, KIND_TRACE

IRQ_TID_BASE = 0x40000000
SCHED_TID = 0x7FFFFFFF


class ExportError(ValueError):
    pass


@dataclass
class Timeline:
    """Timestamped entries of one clock domain, with the conversion to export units."""

    domain_id: Optional[int]
    domain: Optional[ClockDomain]
    entries: List[Entry]
    skipped_untimestamped: int = 0
    skipped_other_domain: int = 0
    time_base: str = ""

    def us(self, e: Entry) -> float:
        if self.domain is not None and self.domain.frequency_hz:
            return e.ticks * 1_000_000 / self.domain.frequency_hz
        return float(e.ticks)


def build_timeline(cap: Capture, domain: Optional[int] = None) -> Timeline:
    timed = [e for e in cap.entries if e.record.timestamp is not None]
    untimed = len(cap.entries) - len(timed)
    if domain is None:
        first = next((e for e in timed if e.record.kind == KIND_TRACE), timed[0] if timed else None)
        domain = first.record.clock_domain if first else None
    sel = [e for e in timed if e.record.clock_domain == domain]
    dom = None
    for e in sel:
        if e.session and domain in e.session.domains:
            dom = e.session.domains[domain]
            break
    if dom is not None and dom.frequency_hz:
        base = (f"clock domain {domain}: ticks converted with session frequency "
                f"{dom.frequency_hz} Hz")
    else:
        base = (f"clock domain {domain}: no session frequency; timestamps are RAW TICKS shown as "
                "if they were microseconds (Chrome) / nanoseconds (CTF)")
    return Timeline(domain, dom, sel, untimed, len(timed) - len(sel), base)


def _name(e: Entry, dictionary: Optional[Dictionary], default: str) -> str:
    d = dictionary.get(e.record.event_id) if dictionary and e.record.event_id else None
    return d.text if d else (f"0x{e.record.event_id:08x}" if e.record.event_id else default)


def _labelled(op: int, rest, dictionary_fields=None) -> Dict[str, object]:
    sig = TRACE_OP_SIGNATURES.get(op)
    labels = list(sig[1]) if sig else []
    if op == 3 and dictionary_fields:
        labels = dictionary_fields
    out = {}
    for i, a in enumerate(rest):
        key = labels[i] if i < len(labels) and labels[i] else f"arg{i}"
        out[key] = json_value(a)
    return out


def to_chrome(cap: Capture, dictionary: Optional[Dictionary], *, domain: Optional[int] = None,
              include_logs: bool = True) -> dict:
    tl = build_timeline(cap, domain)
    ev: List[dict] = []
    pids, tids = set(), {}
    task_names: Dict[int, str] = {}
    open_spans: Dict[Tuple[int, int, int], Tuple[Entry, dict]] = {}
    open_tasks: Dict[Tuple[int, int], Tuple[Entry, int]] = {}
    open_async: Dict[Tuple[str, int], dict] = {}
    irq_depth: Dict[Tuple[int, int], int] = {}
    orphans = 0

    def track(e: Entry) -> Tuple[int, int]:
        pid = e.record.core if e.record.core is not None else 0
        tid = e.record.context if e.record.context is not None else 0
        pids.add(pid)
        tids.setdefault((pid, tid), None)
        return pid, tid

    for e in sorted(tl.entries, key=lambda x: x.ticks):
        r = e.record
        ts = tl.us(e)
        sidx = e.session.index if e.session else -1
        if r.kind == KIND_TRACE and r.args and r.args[0].char == "u":
            op = r.args[0].value
            rest = r.args[1:]
            name = _name(e, dictionary, TRACE_OPS.get(op, f"op{op}"))
            pid, tid = track(e)
            vals = [a.value for a in rest]
            jvals = [json_value(a) for a in rest]
            if op == 1 and len(jvals) >= 1:
                span = {"ph": "B", "name": name, "cat": "clio.span", "ts": ts, "pid": pid,
                        "tid": tid, "args": {"span_id": jvals[0],
                                             "parent_span_id": jvals[1] if len(jvals) > 1 else None}}
                open_spans[(sidx, pid, jvals[0])] = (e, span)
            elif op == 2 and len(jvals) >= 1:
                beg = open_spans.pop((sidx, pid, jvals[0]), None)
                if beg is None:
                    orphans += 1
                    ev.append({"ph": "i", "s": "t", "name": f"{name} (span end without begin)",
                               "cat": "clio.span", "ts": ts, "pid": pid, "tid": tid,
                               "args": {"span_id": jvals[0], "clio.orphan_end": True}})
                else:
                    be, span = beg
                    span = dict(span, ph="X", dur=max(0.0, ts - span["ts"]))
                    ev.append(span)
            elif op == 3:
                d = dictionary.get(r.event_id) if dictionary and r.event_id else None
                ev.append({"ph": "i", "s": "t", "name": name, "cat": "clio.instant", "ts": ts,
                           "pid": pid, "tid": tid,
                           "args": _labelled(op, rest, d.fields if d else None)})
            elif op == 4 and jvals:
                ev.append({"ph": "C", "name": name, "cat": "clio.counter", "ts": ts, "pid": pid,
                           "args": {"value": jvals[0]}})
            elif op in (5, 6) and rest and rest[0].char == "u":
                key = ("async", vals[0])
                if op == 5:
                    b = {"ph": "b", "name": name, "cat": "clio.async", "id2": {"local": hex(vals[0])},
                         "ts": ts, "pid": pid, "tid": tid, "args": {"correlation_id": jvals[0]}}
                    open_async[key] = b
                    ev.append(b)
                else:
                    b = open_async.pop(key, None)
                    if b is None:
                        orphans += 1
                        ev.append({"ph": "i", "s": "t", "name": f"{name} (async end without begin)",
                                   "cat": "clio.async", "ts": ts, "pid": pid, "tid": tid,
                                   "args": {"correlation_id": jvals[0], "clio.orphan_end": True}})
                    else:
                        ev.append({"ph": "e", "name": b["name"], "cat": "clio.async",
                                   "id2": b["id2"], "ts": ts, "pid": b["pid"], "tid": b["tid"]})
            elif op in (28, 29) and len(jvals) >= 2:
                key = (f"dma{jvals[0]}", jvals[1])
                if op == 28:
                    b = {"ph": "b", "name": f"DMA ch{jvals[0]}", "cat": "clio.dma",
                         "id2": {"local": f"dma{jvals[0]}:{jvals[1]}"}, "ts": ts, "pid": pid,
                         "tid": tid, "args": _labelled(op, rest)}
                    open_async[key] = b
                    ev.append(b)
                else:
                    b = open_async.pop(key, None)
                    if b is None:
                        orphans += 1
                        ev.append({"ph": "i", "s": "t", "name": f"DMA ch{jvals[0]} complete "
                                   "(without submit)", "cat": "clio.dma", "ts": ts, "pid": pid,
                                   "tid": tid, "args": _labelled(op, rest)})
                    else:
                        ev.append({"ph": "e", "name": b["name"], "cat": "clio.dma", "id2": b["id2"],
                                   "ts": ts, "pid": b["pid"], "tid": b["tid"],
                                   "args": _labelled(op, rest)})
            elif op == 16 and jvals:
                tids[(pid, SCHED_TID)] = f"core {pid} scheduler"
                prev = open_tasks.pop((sidx, pid), None)
                if prev is not None:
                    pe, ptask = prev
                    ev.append(_task_slice(tl, pe, ts, ptask, task_names, pid, complete=True,
                                          note="switched in over a running task without switch-out"))
                open_tasks[(sidx, pid)] = (e, jvals[0])
            elif op == 17 and jvals:
                prev = open_tasks.pop((sidx, pid), None)
                if prev is not None and prev[1] == jvals[0]:
                    ev.append(_task_slice(tl, prev[0], ts, jvals[0], task_names, pid, complete=True,
                                          reason=jvals[1] if len(jvals) > 1 else None))
                else:
                    if prev is not None:
                        open_tasks[(sidx, pid)] = prev
                    orphans += 1
                    ev.append({"ph": "i", "s": "t", "name": f"switch out task {jvals[0]} "
                               "(no matching switch in)", "cat": "clio.sched", "ts": ts,
                               "pid": pid, "tid": SCHED_TID, "args": {"task_id": jvals[0]}})
            elif op == 18 and len(rest) >= 2 and rest[0].char == "u":
                task_names[vals[0]] = str(jvals[1])
                tids[(pid, vals[0])] = str(jvals[1])
                ev.append({"ph": "i", "s": "t", "name": f"task create {jvals[1]}", "cat": "clio.sched",
                           "ts": ts, "pid": pid, "tid": tid, "args": _labelled(op, rest)})
            elif op in (20, 21) and rest and rest[0].char == "u":
                irq_tid = IRQ_TID_BASE + vals[0]
                tids[(pid, irq_tid)] = f"IRQ {vals[0]}"
                key = (pid, vals[0])
                if op == 20:
                    irq_depth[key] = irq_depth.get(key, 0) + 1
                    ev.append({"ph": "B", "name": f"IRQ {vals[0]}", "cat": "clio.irq", "ts": ts,
                               "pid": pid, "tid": irq_tid, "args": {"irq": jvals[0]}})
                elif irq_depth.get(key, 0) > 0:
                    irq_depth[key] -= 1
                    ev.append({"ph": "E", "ts": ts, "pid": pid, "tid": irq_tid, "cat": "clio.irq",
                               "name": f"IRQ {vals[0]}"})
                else:
                    orphans += 1
                    ev.append({"ph": "i", "s": "t", "name": f"IRQ {vals[0]} exit without enter",
                               "cat": "clio.irq", "ts": ts, "pid": pid, "tid": irq_tid,
                               "args": {"irq": jvals[0], "clio.orphan_end": True}})
            else:
                ev.append({"ph": "i", "s": "t", "name": f"{TRACE_OPS.get(op, f'op{op}')} {name}"
                           if name != TRACE_OPS.get(op) else name, "cat": "clio.trace",
                           "ts": ts, "pid": pid, "tid": tid, "args": _labelled(op, rest)})
        elif r.kind in (KIND_LOG, KIND_TEXT, KIND_EVENT) and include_logs:
            pid, tid = track(e)
            rr = render(e, dictionary)
            ev.append({"ph": "i", "s": "t", "name": rr.text[:200], "cat": "clio.log", "ts": ts,
                       "pid": pid, "tid": tid,
                       "args": {"level": r.level_name, "module": module_label(e, dictionary),
                                "sequence": r.sequence}})
        elif r.kind == KIND_METRIC and r.args and r.args[0].char == "u":
            mtype = r.args[0].value
            if mtype in (1, 2, 3, 6) and len(r.args) >= 2:
                pid, _ = track(e)
                ev.append({"ph": "C", "name": _name(e, dictionary, "metric"), "cat": "clio.metric",
                           "ts": ts, "pid": pid, "args": {"value": json_value(r.args[1])}})

    incomplete = 0
    for (sidx, pid, sid), (be, span) in open_spans.items():
        incomplete += 1
        span = dict(span)
        span["args"] = dict(span["args"], **{"clio.incomplete": True,
                                             "clio.note": "span begin without end; no end time "
                                                          "invented"})
        ev.append(span)
    for (sidx, pid), (be, task) in open_tasks.items():
        incomplete += 1
        ev.append(_task_slice(tl, be, None, task, task_names, pid, complete=False))
    for b in open_async.values():
        incomplete += 1
        b["args"] = dict(b.get("args", {}), **{"clio.incomplete": True})
    for (pid, irq), depth in irq_depth.items():
        incomplete += depth
    meta = []
    for pid in sorted(pids | {p for p, _ in tids}):
        meta.append({"ph": "M", "name": "process_name", "pid": pid, "args": {"name": f"core {pid}"}})
    for (pid, tid), nm in sorted(tids.items()):
        if nm is None:
            nm = task_names.get(tid, f"context {tid}")
        meta.append({"ph": "M", "name": "thread_name", "pid": pid, "tid": tid, "args": {"name": nm}})
    ev.sort(key=lambda x: x.get("ts", 0))
    return {
        "traceEvents": meta + ev,
        "displayTimeUnit": "ns",
        "otherData": {
            "generator": "clio trace",
            "time_base": tl.time_base,
            "skipped_records_without_timestamp": tl.skipped_untimestamped,
            "skipped_records_other_clock_domain": tl.skipped_other_domain,
            "incomplete": incomplete,
            "orphan_ends": orphans,
        },
    }


def _task_slice(tl: Timeline, begin: Entry, end_us: Optional[float], task: int, names, pid: int,
                complete: bool, reason=None, note=None) -> dict:
    ts = tl.us(begin)
    nm = f"task {names.get(task, task)}"
    args = {"task_id": task}
    if reason is not None:
        args["reason"] = reason
    if note:
        args["clio.note"] = note
    if complete:
        return {"ph": "X", "name": nm, "cat": "clio.sched", "ts": ts, "dur": max(0.0, end_us - ts),
                "pid": pid, "tid": SCHED_TID, "args": args}
    args["clio.incomplete"] = True
    args["clio.note"] = "switched in, no switch out recorded; no end time invented"
    return {"ph": "B", "name": nm, "cat": "clio.sched", "ts": ts, "pid": pid, "tid": SCHED_TID,
            "args": args}


# --- CTF 1.8 -----------------------------------------------------------------------------------

_CTF_TYPES = {"u": "uint64_t", "p": "uint64_t", "i": "int64_t", "e": "int64_t", "s": "string",
              "B": "string", "b": "uint8_t", "c": "uint8_t", "f": "string", "d": "string"}


@dataclass
class CtfClass:
    id: int
    name: str
    fields: List[Tuple[str, str]]  # (ctf type, field name)


def _ctf_classes() -> Dict[str, CtfClass]:
    classes: Dict[str, CtfClass] = {}

    def add(name, fields):
        classes[name] = CtfClass(len(classes), name, fields)

    add("clio:log", [("string", "module"), ("string", "message")])
    add("clio:metric", [("string", "name"), ("uint8_t", "metric_type"), ("int64_t", "value"),
                        ("string", "detail")])
    add("clio:profile", [("string", "name"), ("uint64_t", "scope_id"), ("uint64_t", "calls"),
                         ("uint64_t", "inclusive_ticks"), ("uint64_t", "exclusive_ticks"),
                         ("uint64_t", "max_inclusive_ticks")])
    add("clio:other", [("string", "kind"), ("string", "text")])
    for op, opname in TRACE_OPS.items():
        sig, labels = TRACE_OP_SIGNATURES[op]
        if sig is None:
            fields = [("string", "tracepoint"), ("string", "args")]
        else:
            fields = [("string", "tracepoint")] + [(_CTF_TYPES[c], l) for c, l in zip(sig, labels)]
        add(f"clio:{opname}", fields)
    return classes


def _ctf_metadata(classes, dom: Optional[ClockDomain], domain_id, trace_uuid: _uuid.UUID,
                  time_base: str) -> str:
    freq = dom.frequency_hz if dom and dom.frequency_hz else 1_000_000_000
    desc = time_base.replace('"', "'")
    out = [
        "/* CTF 1.8 */",
        "typealias integer { size = 8; align = 8; signed = false; } := uint8_t;",
        "typealias integer { size = 16; align = 8; signed = false; } := uint16_t;",
        "typealias integer { size = 32; align = 8; signed = false; } := uint32_t;",
        "typealias integer { size = 64; align = 8; signed = false; } := uint64_t;",
        "typealias integer { size = 64; align = 8; signed = true; } := int64_t;",
        "trace {",
        "    major = 1;",
        "    minor = 8;",
        f'    uuid = "{trace_uuid}";',
        "    byte_order = le;",
        "    packet.header := struct {",
        "        uint32_t magic;",
        "        uint8_t uuid[16];",
        "        uint32_t stream_id;",
        "    };",
        "};",
        "env {",
        '    domain = "clio";',
        '    tracer_name = "clio";',
        f"    clio_clock_domain = {domain_id if domain_id is not None else -1};",
        "};",
        "clock {",
        "    name = clio_clock;",
        f'    description = "{desc}";',
        f"    freq = {freq};",
        "    offset = 0;",
        f"    absolute = {'true' if dom is not None and dom.kind == 2 else 'false'};",
        "};",
        "typealias integer { size = 64; align = 8; signed = false; map = clock.clio_clock.value; }"
        " := uint64_clock_t;",
        "stream {",
        "    id = 0;",
        "    packet.context := struct {",
        "        uint64_clock_t timestamp_begin;",
        "        uint64_clock_t timestamp_end;",
        "        uint64_t content_size;",
        "        uint64_t packet_size;",
        "        uint32_t cpu_id;",
        "    };",
        "    event.header := struct {",
        "        uint32_t id;",
        "        uint64_clock_t timestamp;",
        "    };",
        "    event.context := struct {",
        "        uint32_t sequence;",
        "        uint32_t context_id;",
        "        uint8_t level;",
        "        uint16_t module_id;",
        "        uint32_t event_id;",
        "        uint8_t flags;",
        "    };",
        "};",
    ]
    for c in classes.values():
        out.append("event {")
        out.append(f'    name = "{c.name}";')
        out.append(f"    id = {c.id};")
        out.append("    stream_id = 0;")
        out.append("    fields := struct {")
        for t, n in c.fields:
            out.append(f"        {t} _{n};")
        out.append("    };")
        out.append("};")
    return "\n".join(out) + "\n"


def _ctf_value(t: str, v) -> bytes:
    if t == "string":
        s = v if isinstance(v, str) else str(v)
        return s.replace("\x00", "").encode("utf-8") + b"\x00"
    if t == "uint8_t":
        try:
            return struct.pack("<B", int(v) & 0xFF)
        except (TypeError, ValueError) as exc:
            raise ExportError(f"uint8_t value {v!r} is not an integer") from exc
    if t == "uint64_t":
        try:
            return struct.pack("<Q", int(v) & 0xFFFFFFFFFFFFFFFF)
        except (TypeError, ValueError) as exc:
            raise ExportError(f"uint64_t value {v!r} is not an integer") from exc
    if t == "int64_t":
        try:
            iv = int(v)
        except (TypeError, ValueError) as exc:
            raise ExportError(f"int64_t value {v!r} is not an integer") from exc
        if iv < -(1 << 63) or iv >= (1 << 63):
            raise ExportError(f"int64_t value {iv} out of range")
        return struct.pack("<q", iv)
    raise ExportError(t)


def _ctf_event(e: Entry, dictionary, classes) -> Tuple[CtfClass, List[object]]:
    r = e.record
    if r.kind == KIND_TRACE and r.args and r.args[0].char == "u" and r.args[0].value in TRACE_OPS:
        op = r.args[0].value
        c = classes[f"clio:{TRACE_OPS[op]}"]
        rest = r.args[1:]
        name = _name(e, dictionary, TRACE_OPS[op])
        sig = TRACE_OP_SIGNATURES[op][0]
        if sig is None:
            return c, [name, ", ".join(f"{k}={v}" for k, v in _labelled(op, rest).items())]
        rsig = "".join(a.char for a in rest)
        if rsig != sig:
            return classes["clio:other"], ["trace", render(e, dictionary).text]
        vals: List[object] = [name]
        for a in rest:
            vals.append(a.value.hex() if a.char == "B" else
                        (format_value(a) if a.char in "fd" else a.value))
        return c, vals
    if r.kind == KIND_METRIC and r.args and r.args[0].char == "u":
        mtype = r.args[0].value
        value = r.args[1].value if len(r.args) > 1 and r.args[1].char == "i" else 0
        return classes["clio:metric"], [_name(e, dictionary, "metric"), mtype, value,
                                        render(e, dictionary).text]
    if r.kind == KIND_PROFILE and r.signature == "uuuuu":
        return classes["clio:profile"], [_name(e, dictionary, "profile")] + [a.value for a in r.args]
    if r.kind in (KIND_LOG, KIND_TEXT, KIND_EVENT):
        return classes["clio:log"], [module_label(e, dictionary), render(e, dictionary).text]
    return classes["clio:other"], [r.kind_name, render(e, dictionary).text]


def _count_span_problems(entries: List[Entry]) -> Tuple[int, int]:
    """Count incomplete spans and orphan span ends in a timeline."""
    open_spans: Dict[Tuple[int, int, object], bool] = {}
    orphans = 0
    for e in sorted(entries, key=lambda x: x.ticks):
        r = e.record
        if r.kind == KIND_TRACE and len(r.args) >= 2 and r.args[0].char == "u":
            op = r.args[0].value
            sid = json_value(r.args[1])
            sidx = e.session.index if e.session else -1
            pid = r.core if r.core is not None else 0
            key = (sidx, pid, sid)
            if op == 1:
                open_spans[key] = True
            elif op == 2:
                if open_spans.pop(key, None) is None:
                    orphans += 1
    return len(open_spans), orphans


def to_ctf(cap: Capture, dictionary: Optional[Dictionary], out_dir: str, *,
           domain: Optional[int] = None) -> dict:
    tl = build_timeline(cap, domain)
    classes = _ctf_classes()
    trace_uuid = _uuid.uuid4()
    os.makedirs(out_dir, exist_ok=True)
    with open(os.path.join(out_dir, "metadata"), "w", encoding="utf-8") as f:
        f.write(_ctf_metadata(classes, tl.domain, tl.domain_id, trace_uuid, tl.time_base))
    by_core: Dict[int, List[Entry]] = {}
    for e in tl.entries:
        by_core.setdefault(e.record.core if e.record.core is not None else 0, []).append(e)
    counts = {}
    negative = 0
    overflow_time = 0
    for core, entries in sorted(by_core.items()):
        entries = sorted(entries, key=lambda x: x.ticks)
        body = bytearray()
        n = 0
        good = []
        for e in entries:
            if e.ticks < 0:
                negative += 1
                continue
            if e.ticks >= (1 << 64):
                overflow_time += 1
                continue
            c, vals = _ctf_event(e, dictionary, classes)
            r = e.record
            body += struct.pack("<IQ", c.id, e.ticks)
            body += struct.pack("<IIBHIB", r.sequence & 0xFFFFFFFF, (r.context or 0) & 0xFFFFFFFF,
                                r.level & 0xFF, r.module & 0xFFFF, r.event_id & 0xFFFFFFFF,
                                r.flags & 0xFF)
            for (t, _), v in zip(c.fields, vals):
                body += _ctf_value(t, v)
            good.append(e)
            n += 1
        tb = good[0].ticks if good else 0
        te = good[-1].ticks if good else 0
        header = struct.pack("<I", 0xC1FC1FC1) + trace_uuid.bytes + struct.pack("<I", 0)
        ctx_len = 8 * 4 + 4
        total_bits = (len(header) + ctx_len + len(body)) * 8
        ctx = struct.pack("<QQQQI", tb, te, total_bits, total_bits, core & 0xFFFFFFFF)
        with open(os.path.join(out_dir, f"stream_core{core}"), "wb") as f:
            f.write(header + ctx + body)
        counts[core] = n
    incomplete, orphans = _count_span_problems(tl.entries)
    return {"events": sum(counts.values()), "per_core": counts, "time_base": tl.time_base,
            "skipped_records_without_timestamp": tl.skipped_untimestamped,
            "skipped_records_other_clock_domain": tl.skipped_other_domain,
            "skipped_negative_time": negative,
            "skipped_overflow_time": overflow_time,
            "incomplete": incomplete,
            "orphan_ends": orphans}
