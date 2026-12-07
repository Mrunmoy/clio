# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Capture health report."""

from __future__ import annotations

from collections import Counter
from typing import Dict, Optional

from .dictionary import Dictionary
from .model import Capture
from .render import module_label, render
from .wire import (
    COUNTER_SATURATED,
    KIND_LOSS,
    KIND_TRACE,
    LOSS_COUNTER_NAMES,
    TAG_UNSIGNED,
)

# Counters that stand for records which consumed a sequence number but never reached the
# capture. The spec does not say whether ring drops (1, 2) are also counted by the logger (3),
# so two bases are evaluated; see docs/HOST_TOOLS.md.
LOGGER_BASIS = (3, 5, 6, 7, 8)
RING_BASIS = (1, 2, 5, 6, 7, 8)


def _loss_totals(cap: Capture) -> Dict[int, Dict[int, int]]:
    """Latest (cumulative) value of each loss counter per session."""
    out: Dict[int, Dict[int, int]] = {}
    for e in cap.entries:
        r = e.record
        if r.kind != KIND_LOSS:
            continue
        sidx = e.session.index if e.session else -1
        a = r.args
        for i in range(0, len(a) - 1, 2):
            if a[i].tag == TAG_UNSIGNED and a[i + 1].tag == TAG_UNSIGNED:
                cur = out.setdefault(sidx, {})
                cur[a[i].value] = max(cur.get(a[i].value, 0), a[i + 1].value)
    return out


def analyse(cap: Capture, dictionary: Optional[Dictionary]) -> dict:
    kinds, levels, modules = Counter(), Counter(), Counter()
    unknown = sig_mismatch = truncated = trailing = 0
    span_open: Dict[tuple, int] = {}
    span_orphan = 0
    for e in cap.entries:
        r = e.record
        kinds[r.kind_name] += 1
        levels[r.level_name] += 1
        modules[module_label(e, dictionary)] += 1
        truncated += r.truncated
        trailing += bool(r.trailing)
        rr = render(e, dictionary)
        unknown += rr.unknown
        sig_mismatch += rr.signature_mismatch
        if r.kind == KIND_TRACE and len(r.args) >= 2 and r.args[0].char == "u":
            op, sid = r.args[0].value, r.args[1].value
            key = (e.session.index if e.session else -1, r.core, sid)
            if op == 1:
                span_open[key] = r.sequence
            elif op == 2:
                if span_open.pop(key, None) is None:
                    span_orphan += 1

    totals = _loss_totals(cap)
    observed_by_session = Counter()
    for g in cap.gaps:
        observed_by_session[g.session] += g.count
    sessions = sorted(set(totals) | set(observed_by_session))
    loss_report = []
    all_reconciled = True
    for s in sessions:
        cnt = totals.get(s, {})
        saturated = [LOSS_COUNTER_NAMES.get(k, k) for k, v in cnt.items() if v == COUNTER_SATURATED]
        logger_total = sum(cnt.get(k, 0) for k in LOGGER_BASIS)
        ring_total = sum(cnt.get(k, 0) for k in RING_BASIS)
        observed = observed_by_session.get(s, 0)
        if saturated:
            ok = observed >= min(logger_total, ring_total)
            basis = "counters saturated: reported loss is a lower bound"
        elif observed == logger_total:
            ok, basis = True, "logger_dropped + sink + reservation counters"
        elif observed == ring_total:
            ok, basis = True, "ring + sink + reservation counters"
        else:
            ok, basis = False, "neither accounting basis matches the observed gaps"
        all_reconciled &= ok
        loss_report.append({
            "session": s,
            "counters": {LOSS_COUNTER_NAMES.get(k, f"counter{k}"): v for k, v in sorted(cnt.items())},
            "reported_loss_logger_basis": logger_total,
            "reported_loss_ring_basis": ring_total,
            "observed_missing_sequences": observed,
            "reconciles": ok,
            "basis": basis,
            "saturated": saturated,
        })

    rollovers = [{"session": s, "domain": d, "count": n} for (s, d), n in cap.time.rollovers.items()]
    return {
        "input": "capture file" if cap.is_capture else "raw framed stream",
        "records": len(cap.entries),
        "sessions": [s.to_json() for s in cap.sessions],
        "session_errors": [f"offset {o}: {m}" for o, m in cap.session_errors],
        "by_kind": dict(kinds),
        "by_level": dict(levels),
        "by_module": dict(modules),
        "stream": cap.stats.as_dict(),
        "unknown_event_ids": unknown,
        "signature_mismatches": sig_mismatch,
        "truncated_records": truncated,
        "records_with_trailing_bytes": trailing,
        "sequence": {
            "gaps": len(cap.gaps),
            "missing_records": sum(g.count for g in cap.gaps),
            "duplicates": cap.duplicates,
            "late_arrivals": cap.late,
            "max_reorder_distance": max((t.max_reorder for t in cap.trackers), default=0),
            "gap_list": [{"session": g.session, "first": g.first_missing & 0xFFFFFFFF,
                          "last": g.last_missing & 0xFFFFFFFF, "count": g.count}
                         for g in cap.gaps[:100]],
        },
        "loss": loss_report,
        "loss_reconciles": all_reconciled,
        "spans": {"incomplete": len(span_open), "end_without_begin": span_orphan},
        "timestamps": {
            "rollovers": rollovers,
            "non_monotonic": cap.time.backsteps[:100],
            "non_monotonic_count": len(cap.time.backsteps),
            "out_of_range_for_counter_bits": cap.time.out_of_range[:100],
            "records_without_timestamp": sum(1 for e in cap.entries if e.record.timestamp is None),
        },
    }


def format_text(rep: dict) -> str:
    L = [f"Clio capture health report ({rep['input']})", ""]
    L.append(f"records: {rep['records']}   sessions: {len(rep['sessions'])}")
    for s in rep["sessions"]:
        L.append(f"  session {s['index']}: build_id={s['build_id'] or '-'} boot_id={s['boot_id']} "
                 f"domains={len(s['clock_domains'])}")
    for e in rep["session_errors"]:
        L.append(f"  malformed session record: {e}")
    st = rep["stream"]
    L.append(f"frames: {st['frames']}  corrupted: {st['corrupted']} (crc {st['crc_errors']}, cobs "
             f"{st['cobs_errors']}, malformed {st['malformed']})  incomplete tail bytes: "
             f"{st['incomplete_tail_bytes']}")
    for title, key in (("by kind", "by_kind"), ("by level", "by_level"), ("by module", "by_module")):
        L.append(f"{title}: " + ", ".join(f"{k}={v}" for k, v in sorted(rep[key].items())))
    L.append(f"unknown event ids: {rep['unknown_event_ids']}   signature mismatches: "
             f"{rep['signature_mismatches']}   truncated: {rep['truncated_records']}   trailing "
             f"bytes: {rep['records_with_trailing_bytes']}")
    sq = rep["sequence"]
    L.append(f"sequence: {sq['gaps']} gaps, {sq['missing_records']} missing records, "
             f"{sq['duplicates']} duplicates, {sq['late_arrivals']} late, max reorder "
             f"{sq['max_reorder_distance']}")
    for g in sq["gap_list"][:20]:
        L.append(f"  session {g['session']}: missing {g['first']}..{g['last']} ({g['count']})")
    L.append("loss accounting:")
    if not rep["loss"]:
        L.append("  no loss records and no gaps")
    for l in rep["loss"]:
        L.append(f"  session {l['session']}: device reported {l['reported_loss_logger_basis']} "
                 f"(logger basis) / {l['reported_loss_ring_basis']} (ring basis), observed "
                 f"{l['observed_missing_sequences']} missing -> "
                 f"{'RECONCILES' if l['reconciles'] else 'DOES NOT RECONCILE'} ({l['basis']})")
        if l["counters"]:
            L.append("    counters: " + ", ".join(f"{k}={v}" for k, v in l["counters"].items()))
    sp = rep["spans"]
    L.append(f"spans: {sp['incomplete']} incomplete (begin without end), {sp['end_without_begin']} "
             "end without begin")
    ts = rep["timestamps"]
    L.append(f"timestamps: {ts['records_without_timestamp']} records without timestamp, "
             f"{ts['non_monotonic_count']} non-monotonic steps, "
             f"{sum(r['count'] for r in ts['rollovers'])} counter rollovers, "
             f"{len(ts['out_of_range_for_counter_bits'])} values wider than counter_bits")
    for b in ts["non_monotonic"][:10]:
        L.append(f"  seq {b['sequence']}: domain {b['domain']} core {b['core']} went back from "
                 f"{b['previous_ticks']} to {b['ticks']}")
    return "\n".join(L) + "\n"
