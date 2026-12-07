# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Rendering of records against the dictionary."""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import List, Optional, Tuple

from .dictionary import Dictionary, Entry as DictEntry
from .model import Entry, format_time
from .wire import (
    KIND_CRASH,
    KIND_EVENT,
    KIND_LOG,
    KIND_LOSS,
    KIND_METRIC,
    KIND_PROFILE,
    KIND_SESSION,
    KIND_TEXT,
    KIND_TRACE,
    LOSS_COUNTER_NAMES,
    TAG_BOOL,
    TAG_BYTES,
    TAG_CHAR,
    TAG_DOUBLE,
    TAG_ENUM,
    TAG_FLOAT,
    TAG_POINTER,
    TAG_SIGNED,
    TAG_STRING,
    TAG_UNSIGNED,
    Arg,
)

TRACE_OPS = {
    1: "span_begin",
    2: "span_end",
    3: "instant",
    4: "counter",
    5: "async_begin",
    6: "async_end",
    16: "task_switch_in",
    17: "task_switch_out",
    18: "task_create",
    19: "task_delete",
    20: "irq_enter",
    21: "irq_exit",
    22: "block",
    23: "wakeup",
    24: "lock_acquire",
    25: "lock_release",
    26: "queue_send",
    27: "queue_receive",
    28: "dma_submit",
    29: "dma_complete",
    30: "timer_expire",
    31: "state_change",
    32: "deferred_run",
    40: "distributed_span",
}

# Expected signatures after the leading `u op` (None = user arguments, unchecked).
TRACE_OP_SIGNATURES = {
    1: ("uu", ["span_id", "parent_span_id"]),
    2: ("u", ["span_id"]),
    3: (None, []),
    4: ("i", ["value"]),
    5: ("u", ["correlation_id"]),
    6: ("u", ["correlation_id"]),
    16: ("u", ["task_id"]),
    17: ("uu", ["task_id", "reason"]),
    18: ("usu", ["task_id", "name", "priority"]),
    19: ("u", ["task_id"]),
    20: ("u", ["irq"]),
    21: ("u", ["irq"]),
    22: ("uu", ["task_id", "object_id"]),
    23: ("uu", ["task_id", "object_id"]),
    24: ("u", ["object_id"]),
    25: ("u", ["object_id"]),
    26: ("uu", ["object_id", "depth"]),
    27: ("uu", ["object_id", "depth"]),
    28: ("uuu", ["channel", "correlation_id", "bytes"]),
    29: ("uuu", ["channel", "correlation_id", "status"]),
    30: ("u", ["timer_id"]),
    31: ("uu", ["machine_id", "state"]),
    32: ("u", ["work_id"]),
    40: ("Buuu", ["trace_id", "span_id", "parent_span_id", "flags"]),
}

METRIC_TYPES = {1: "counter", 2: "up_down", 3: "gauge", 4: "histogram", 5: "min_max", 6: "high_water"}


def format_value(a: Arg) -> str:
    v = a.value
    if a.tag == TAG_BOOL:
        return "true" if v else "false"
    if a.tag in (TAG_FLOAT, TAG_DOUBLE):
        if math.isnan(v) or math.isinf(v):
            return str(v)
        return f"{v:.9g}" if a.tag == TAG_FLOAT else repr(v)
    if a.tag == TAG_STRING:
        return v
    if a.tag == TAG_BYTES:
        return v.hex()
    if a.tag == TAG_POINTER:
        return f"0x{v:x}"
    if a.tag == TAG_CHAR:
        return chr(v) if 0x20 <= v < 0x7F else f"\\x{v:02x}"
    return str(v)


def json_value(a: Arg):
    v = a.value
    if a.tag == TAG_BYTES:
        return v.hex()
    if a.tag in (TAG_FLOAT, TAG_DOUBLE) and (math.isnan(v) or math.isinf(v)):
        return str(v)
    if a.tag == TAG_CHAR:
        return chr(v)
    return v


_HEX_SPECS = {":x", ":X", ":#x", ":#X"}


def _format_hex(iv: int, spec: str) -> str:
    # Match device text_format.cpp: negative signed integers render as 64-bit two's complement.
    u = iv & 0xFFFFFFFFFFFFFFFF
    upper = spec.endswith("X")
    prefix = ("0X" if upper else "0x") if "#" in spec else ""
    digits = f"{u:X}" if upper else f"{u:x}"
    return prefix + digits


def _format_spec_value(val: str, arg: Optional[Arg], spec: str) -> str:
    if spec not in _HEX_SPECS:
        return val
    if arg is not None:
        if arg.tag in (TAG_UNSIGNED, TAG_SIGNED, TAG_ENUM, TAG_POINTER):
            return _format_hex(int(arg.value), spec)
        return val
    try:
        iv = int(val, 0)
    except ValueError:
        return val
    return _format_hex(iv, spec)


def substitute(fmt: str, values: List[str], args: Optional[List[Arg]] = None) -> Tuple[str, int, int]:
    """Replace "{}", "{:x}", "{:X}", "{:#x}", "{:#X}" placeholders in order.

    "{{" and "}}" are literal braces. Returns (text, placeholders, used).
    """
    out = []
    i = 0
    n = len(fmt)
    used = 0
    placeholders = 0
    while i < n:
        c = fmt[i]
        if c == "{" and i + 1 < n and fmt[i + 1] == "{":
            out.append("{")
            i += 2
        elif c == "}" and i + 1 < n and fmt[i + 1] == "}":
            out.append("}")
            i += 2
        elif c == "{":
            close = fmt.find("}", i + 1)
            spec = fmt[i + 1 : close] if close != -1 else None
            if spec == "" or spec in _HEX_SPECS:
                placeholders += 1
                if used < len(values):
                    arg = args[used] if args is not None and used < len(args) else None
                    out.append(_format_spec_value(values[used], arg, spec))
                    used += 1
                else:
                    out.append("<missing>")
                i = close + 1
            else:
                out.append(c)
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out), placeholders, used


@dataclass
class Rendered:
    text: str
    name: Optional[str] = None
    issues: List[str] = field(default_factory=list)
    unknown: bool = False
    signature_mismatch: bool = False


def check_signature(rec_sig: str, dict_sig: str, truncated: bool) -> Optional[str]:
    if rec_sig == dict_sig:
        return None
    if truncated and dict_sig.startswith(rec_sig):
        return None
    return f"argument types {rec_sig!r} do not match dictionary signature {dict_sig!r}"


def render(entry: Entry, dictionary: Optional[Dictionary]) -> Rendered:
    rec = entry.record
    d: Optional[DictEntry] = dictionary.get(rec.event_id) if dictionary and rec.event_id else None
    values = [format_value(a) for a in rec.args]
    issues = list(rec.issues)

    if rec.kind == KIND_SESSION:
        s = entry.session
        if s is not None and s.offset == entry.offset:
            doms = "; ".join(dm.describe() for dm in s.domains.values()) or "no clock domains"
            return Rendered(
                f"session format={s.format_version} build_id={s.build_id.hex() or '-'} "
                f"boot_id={s.boot_id} [{doms}]",
                "session",
            )
        return Rendered("session (malformed: " + " ".join(values) + ")", "session", ["malformed session"])

    if rec.kind == KIND_LOSS:
        parts = []
        a = rec.args
        ok = len(a) % 2 == 0 and all(x.char == "u" for x in a)
        if not ok:
            issues.append(f"loss record signature {rec.signature!r} is not (u,u) pairs")
        for i in range(0, len(a) - 1, 2):
            cid, val = a[i].value, a[i + 1].value
            name = LOSS_COUNTER_NAMES.get(cid, f"counter{cid}")
            sat = "+ (saturated)" if val == 0xFFFFFFFF else ""
            parts.append(f"{name}={val}{sat}")
        return Rendered("loss " + " ".join(parts), "loss", issues)

    if rec.event_id and d is None:
        return Rendered(
            f"<unknown event id 0x{rec.event_id:08x} kind={rec.kind_name}> " + " ".join(values),
            None,
            issues + [f"unknown event id 0x{rec.event_id:08x}"],
            unknown=True,
        )

    if d is not None and d.kind != rec.kind:
        issues.append(f"record kind {rec.kind_name} differs from dictionary kind {d.kind}")

    if rec.kind in (KIND_LOG, KIND_TEXT) and d is not None:
        mismatch = check_signature(rec.signature, d.signature, rec.truncated)
        if mismatch:
            return Rendered(
                f"<{mismatch}; format {d.text!r}> raw args: " + ", ".join(values),
                d.text,
                issues + [mismatch],
                signature_mismatch=True,
            )
        text, ph, used = substitute(d.text, values, rec.args)
        if used < len(values):
            text += " [extra args: " + ", ".join(values[used:]) + "]"
        if ph > len(values) and rec.truncated:
            text += " [arguments omitted: truncated]"
        return Rendered(text, d.text, issues)

    if rec.kind == KIND_TEXT:
        return Rendered("".join(values), None, issues)

    if rec.kind == KIND_EVENT:
        name = d.text if d else "<event>"
        if d is not None:
            mismatch = check_signature(rec.signature, d.signature, rec.truncated)
            if mismatch:
                return Rendered(f"{name} <{mismatch}> raw args: " + ", ".join(values), name,
                                issues + [mismatch], signature_mismatch=True)
        fields = d.fields if d else []
        parts = []
        for i, v in enumerate(values):
            label = fields[i] if i < len(fields) and fields[i] else f"arg{i}"
            parts.append(f"{label}={v}")
        return Rendered(" ".join([name] + parts), name, issues)

    if rec.kind == KIND_TRACE:
        name = d.text if d else "<trace>"
        if not rec.args or rec.args[0].char != "u":
            return Rendered(f"trace {name} <missing op>", name, issues + ["trace record without op"])
        op = rec.args[0].value
        opname = TRACE_OPS.get(op, f"op{op}")
        rest = rec.args[1:]
        sig_names = TRACE_OP_SIGNATURES.get(op)
        if sig_names is None:
            issues.append(f"unknown trace op {op}")
            labels = []
        else:
            sig, labels = sig_names
            rsig = "".join(a.char for a in rest)
            if sig is not None and rsig != sig and not (rec.truncated and sig.startswith(rsig)):
                issues.append(f"trace op {opname} arguments {rsig!r}, expected {sig!r}")
                labels = []
            if op == 3 and d is not None:
                labels = d.fields
        parts = []
        for i, a in enumerate(rest):
            label = labels[i] if i < len(labels) and labels[i] else f"arg{i}"
            parts.append(f"{label}={format_value(a)}")
        return Rendered(f"trace {opname} {name} " + " ".join(parts), name, issues)

    if rec.kind == KIND_METRIC:
        name = d.text if d else "<metric>"
        unit = f" [{','.join(d.fields)}]" if d and d.fields else ""
        if not rec.args or rec.args[0].char != "u":
            return Rendered(f"metric {name} <missing type>", name, issues + ["metric without type"])
        mt = rec.args[0].value
        mtype = METRIC_TYPES.get(mt, f"type{mt}")
        sig = rec.signature[1:]
        a = rec.args
        if mt in (1, 2, 3, 6) and sig == "iu":
            sat = " SATURATED" if a[2].value & 1 else ""
            body = f"value={a[1].value}{sat}"
        elif mt == 5 and sig == "iiu":
            body = f"min={a[1].value} max={a[2].value} count={a[3].value}"
        elif mt == 4 and sig[:3] == "uiu" and sig[3:] == "iu" * a[3].value:
            bk = []
            for i in range(a[3].value):
                bound, cnt = a[4 + 2 * i].value, a[5 + 2 * i].value
                bk.append(f"{'overflow' if bound == (1 << 63) - 1 else '<=' + str(bound)}:{cnt}")
            body = f"count={a[1].value} sum={a[2].value} buckets=[{', '.join(bk)}]"
        else:
            issues.append(f"metric arguments {sig!r} do not match metric type {mtype}")
            body = " ".join(values[1:])
        return Rendered(f"metric {name}{unit} {mtype} {body}", name, issues)

    if rec.kind == KIND_PROFILE:
        name = d.text if d else "<profile>"
        labels = ["scope", "calls", "inclusive_ticks", "exclusive_ticks", "max_inclusive_ticks"]
        if rec.signature != "uuuuu":
            issues.append(f"profile record signature {rec.signature!r}, expected 'uuuuu'")
        parts = [f"{labels[i] if i < 5 else f'arg{i}'}={v}" for i, v in enumerate(values)]
        return Rendered(f"profile {name} " + " ".join(parts), name, issues)

    if rec.kind == KIND_CRASH:
        name = d.text if d else "crash"
        blobs = [a.value for a in rec.args if a.tag == TAG_BYTES and a.value[:4] == b"CLCR"]
        extra = f" ({len(blobs)} embedded crash record(s); use `clio crash`)" if blobs else ""
        return Rendered(f"{name}{extra} " + " ".join(v[:64] for v in values), name, issues)

    name = d.text if d else None
    return Rendered((name or rec.kind_name) + " " + " ".join(values), name, issues)


def module_label(entry: Entry, dictionary: Optional[Dictionary]) -> str:
    rec = entry.record
    d = dictionary.get(rec.event_id) if dictionary and rec.event_id else None
    if d is not None:
        return d.module
    if dictionary:
        name = dictionary.module_name(rec.module)
        if name:
            return name
    return f"mod{rec.module:04x}" if rec.module else "-"


def text_line(entry: Entry, dictionary: Optional[Dictionary], r: Rendered) -> str:
    rec = entry.record
    loc = []
    if rec.core is not None:
        loc.append(f"c{rec.core}")
    if rec.context is not None:
        loc.append(f"ctx={rec.context}")
    if rec.interrupt:
        loc.append("isr")
    flags = []
    if rec.truncated:
        flags.append("TRUNCATED")
    flags.extend(r.issues)
    tail = f"  [{'; '.join(flags)}]" if flags else ""
    return (
        f"#{rec.sequence:<6} {format_time(entry.session, rec, entry.ticks):<24} "
        f"{(' '.join(loc) or '-'):<10} {rec.level_name:<9} {module_label(entry, dictionary)}: "
        f"{r.text}{tail}"
    )


def json_record(entry: Entry, dictionary: Optional[Dictionary], r: Rendered) -> dict:
    rec = entry.record
    out = {
        "offset": entry.offset,
        "kind": rec.kind_name,
        "level": rec.level_name,
        "module": module_label(entry, dictionary),
        "module_id": rec.module,
        "event_id": rec.event_id,
        "sequence": rec.sequence,
        "session": entry.session.index if entry.session else None,
        "truncated": rec.truncated,
        "interrupt": rec.interrupt,
        "context": rec.context,
        "core": rec.core,
        "timestamp": None,
        "text": r.text,
        "args": [{"type": a.char, "value": json_value(a)} for a in rec.args],
        "issues": r.issues,
    }
    if rec.timestamp is not None:
        out["timestamp"] = {
            "ticks": rec.timestamp,
            "extended_ticks": entry.ticks,
            "clock_domain": rec.clock_domain,
            "seconds": entry.seconds,
            "display": format_time(entry.session, rec, entry.ticks),
        }
    return out
