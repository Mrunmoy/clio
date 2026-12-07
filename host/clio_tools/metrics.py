# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Metric record summaries and OTLP/JSON export."""

from __future__ import annotations

import csv
import io
import json
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

from .dictionary import Dictionary
from .model import Capture, Entry
from .render import METRIC_TYPES
from .wire import KIND_METRIC

INT64_MAX = (1 << 63) - 1


class MetricError(ValueError):
    pass


@dataclass
class Histogram:
    count: int
    total: int
    buckets: List[Tuple[int, int]]  # (upper bound inclusive, count)

    def validate(self) -> List[str]:
        issues = []
        bounds = [b for b, _ in self.buckets]
        if any(b2 <= b1 for b1, b2 in zip(bounds, bounds[1:])):
            issues.append("bucket bounds not strictly increasing")
        if bounds and bounds[-1] != INT64_MAX:
            issues.append("last bucket is not the INT64_MAX overflow bucket")
        s = sum(c for _, c in self.buckets)
        if s != self.count:
            issues.append(f"bucket counts sum to {s}, record count is {self.count}")
        return issues

    def percentile(self, q: float) -> Tuple[Optional[float], str]:
        """Estimate the q-quantile (0..1) from bucket counts.

        Linear interpolation inside the bucket; the lower edge of the first bucket is unknown
        and the overflow bucket has no upper edge, so those return bounds, not estimates.
        """
        total = sum(c for _, c in self.buckets)
        if total == 0:
            return None, "no samples"
        rank = q * total
        cum = 0
        prev_bound: Optional[int] = None
        for bound, c in self.buckets:
            if c and cum + c >= rank:
                if bound == INT64_MAX:
                    lo = prev_bound if prev_bound is not None else "-inf"
                    return None, f"> {lo} (in overflow bucket; no upper bound)"
                if prev_bound is None:
                    return float(bound), f"<= {bound} (first bucket; lower edge unknown)"
                frac = (rank - cum) / c
                return prev_bound + frac * (bound - prev_bound), "estimate (linear within bucket)"
            cum += c
            prev_bound = bound
        return None, "rank beyond bucket counts"


@dataclass
class Series:
    event_id: int
    name: str
    unit: str
    module: str
    mtype: int
    samples: int = 0
    first: Optional[object] = None
    last: Optional[object] = None
    minimum: Optional[int] = None
    maximum: Optional[int] = None
    saturated: bool = False
    histogram: Optional[Histogram] = None
    issues: List[str] = field(default_factory=list)
    last_entry: Optional[Entry] = None
    attributes: Dict[str, object] = field(default_factory=dict)


def _parse_metric(e: Entry):
    a = e.record.args
    if not a or a[0].char != "u":
        raise MetricError("missing metric type")
    mtype = a[0].value
    sig = e.record.signature[1:]
    if mtype in (1, 2, 3, 6):
        if sig != "iu":
            raise MetricError(f"metric type {mtype} arguments {sig!r}, expected 'iu'")
        return mtype, {"value": a[1].value, "saturated": bool(a[2].value & 1)}
    if mtype == 5:
        if sig != "iiu":
            raise MetricError(f"min-max arguments {sig!r}, expected 'iiu'")
        return mtype, {"min": a[1].value, "max": a[2].value, "count": a[3].value}
    if mtype == 4:
        if len(sig) < 3 or sig[:3] != "uiu":
            raise MetricError(f"histogram arguments {sig!r}, expected 'uiu' + 'iu'*n")
        n = a[3].value
        if sig[3:] != "iu" * n:
            raise MetricError(f"histogram declares {n} buckets but carries {sig[3:]!r}")
        buckets = [(a[4 + 2 * i].value, a[5 + 2 * i].value) for i in range(n)]
        return mtype, Histogram(a[1].value, a[2].value, buckets)
    raise MetricError(f"unknown metric type {mtype}")


def summarise(cap: Capture, dictionary: Optional[Dictionary]) -> Tuple[List[Series], List[str]]:
    series: Dict[Tuple[int, int], Series] = {}
    errors = []
    for e in cap.entries:
        r = e.record
        if r.kind != KIND_METRIC:
            continue
        try:
            mtype, val = _parse_metric(e)
        except MetricError as exc:
            errors.append(f"seq {r.sequence}: metric 0x{r.event_id:08x}: {exc}")
            continue
        d = dictionary.get(r.event_id) if dictionary else None
        key = (r.event_id, mtype)
        s = series.get(key)
        if s is None:
            s = Series(r.event_id, d.text if d else f"metric_0x{r.event_id:08x}",
                       ",".join(d.fields) if d and d.fields else "", d.module if d else "", mtype)
            if d is None:
                s.issues.append("unknown metric id (not in dictionary)")
            series[key] = s
        s.samples += 1
        s.last_entry = e
        if isinstance(val, Histogram):
            s.issues += [i for i in val.validate() if i not in s.issues]
            s.histogram = val
            s.last = val.count
        elif mtype == 5:
            s.minimum = val["min"] if s.minimum is None else min(s.minimum, val["min"])
            s.maximum = val["max"] if s.maximum is None else max(s.maximum, val["max"])
            s.last = val
        else:
            v = val["value"]
            s.first = v if s.first is None else s.first
            s.last = v
            s.minimum = v if s.minimum is None else min(s.minimum, v)
            s.maximum = v if s.maximum is None else max(s.maximum, v)
            s.saturated = s.saturated or val["saturated"]
    return list(series.values()), errors


PERCENTILES = (0.5, 0.9, 0.99)


def _pct_text(h: Histogram) -> List[str]:
    out = []
    for q in PERCENTILES:
        v, how = h.percentile(q)
        vs = f"{v:.3f}" if v is not None else "n/a"
        out.append(f"p{int(q * 100)}={vs} ({how})")
    return out


def format_text(series: List[Series], errors: List[str]) -> str:
    L = []
    for s in series:
        head = f"{s.name}{' [' + s.unit + ']' if s.unit else ''} ({METRIC_TYPES.get(s.mtype, s.mtype)}"
        head += f", module {s.module})" if s.module else ")"
        L.append(head)
        L.append(f"  samples: {s.samples}")
        if s.histogram:
            h = s.histogram
            L.append(f"  count: {h.count}  sum: {h.total}" +
                     (f"  mean: {h.total / h.count:.3f}" if h.count else ""))
            for b, c in h.buckets:
                L.append(f"    <= {'+inf (overflow)' if b == INT64_MAX else b}: {c}")
            L.append("  percentiles (ESTIMATED from buckets): " + "; ".join(_pct_text(h)))
        elif s.mtype == 5:
            L.append(f"  min: {s.minimum}  max: {s.maximum}  last count: {s.last['count']}")
        else:
            L.append(f"  last: {s.last}  min: {s.minimum}  max: {s.maximum}" +
                     ("  SATURATED" if s.saturated else ""))
        for i in s.issues:
            L.append(f"  issue: {i}")
    for e in errors:
        L.append(f"error: {e}")
    if not series and not errors:
        L.append("no metric records")
    return "\n".join(L) + "\n"


def to_json(series: List[Series], errors: List[str]) -> dict:
    out = []
    for s in series:
        d = {"name": s.name, "event_id": s.event_id, "unit": s.unit, "module": s.module,
             "type": METRIC_TYPES.get(s.mtype, s.mtype), "samples": s.samples, "issues": s.issues}
        if s.histogram:
            h = s.histogram
            d.update(count=h.count, sum=h.total,
                     buckets=[{"le": None if b == INT64_MAX else b, "count": c} for b, c in h.buckets])
            d["percentiles_estimated"] = {}
            for q in PERCENTILES:
                v, how = h.percentile(q)
                d["percentiles_estimated"][f"p{int(q * 100)}"] = {"value": v, "basis": how}
        elif s.mtype == 5:
            d.update(min=s.minimum, max=s.maximum, count=s.last["count"])
        else:
            d.update(last=s.last, min=s.minimum, max=s.maximum, saturated=s.saturated)
        out.append(d)
    return {"metrics": out, "errors": errors}


def to_csv(series: List[Series]) -> str:
    buf = io.StringIO()
    w = csv.writer(buf)
    w.writerow(["name", "event_id", "type", "unit", "samples", "last", "min", "max", "count",
                "sum", "p50_est", "p90_est", "p99_est", "issues"])
    for s in series:
        p = ["", "", ""]
        count = total = ""
        last = s.last
        if s.histogram:
            count, total = s.histogram.count, s.histogram.total
            p = [(lambda v: "" if v is None else f"{v:.3f}")(s.histogram.percentile(q)[0])
                 for q in PERCENTILES]
            last = ""
        elif s.mtype == 5:
            count, last = s.last["count"], ""
        w.writerow([s.name, f"0x{s.event_id:08x}", METRIC_TYPES.get(s.mtype, s.mtype), s.unit,
                    s.samples, last, s.minimum if s.minimum is not None else "",
                    s.maximum if s.maximum is not None else "", count, total, *p,
                    "; ".join(s.issues)])
    return buf.getvalue()


def _time_fields(e: Optional[Entry]) -> Tuple[dict, List[dict]]:
    """OTLP timeUnixNano only from a realtime_unix clock domain; otherwise omitted and the raw
    ticks are carried as attributes (never invented wall-clock time)."""
    if e is None or e.record.timestamp is None:
        return {}, []
    dom = e.session.domains.get(e.record.clock_domain) if e.session else None
    if dom is not None and dom.kind == 2:
        return {"timeUnixNano": str(e.ticks)}, []
    return {}, [
        {"key": "clio.timestamp_ticks", "value": {"intValue": str(e.ticks)}},
        {"key": "clio.clock_domain", "value": {"intValue": str(e.record.clock_domain)}},
    ]


def to_otlp(series: List[Series], cap: Capture, service_name: str = "clio-device") -> dict:
    metrics = []
    for s in series:
        tf, tattrs = _time_fields(s.last_entry)
        base_attrs = [{"key": "clio.event_id", "value": {"intValue": str(s.event_id)}}] + tattrs
        if s.module:
            base_attrs.append({"key": "clio.module", "value": {"stringValue": s.module}})
        m = {"name": s.name, "unit": s.unit, "description": f"clio {METRIC_TYPES.get(s.mtype)}"}
        if s.mtype in (1, 2):
            m["sum"] = {
                "aggregationTemporality": "AGGREGATION_TEMPORALITY_CUMULATIVE",
                "isMonotonic": s.mtype == 1,
                "dataPoints": [dict(tf, asInt=str(s.last), attributes=base_attrs)],
            }
        elif s.mtype in (3, 6):
            m["gauge"] = {"dataPoints": [dict(tf, asInt=str(s.last), attributes=base_attrs)]}
        elif s.mtype == 5:
            m["gauge"] = {"dataPoints": [
                dict(tf, asInt=str(s.minimum),
                     attributes=base_attrs + [{"key": "clio.stat", "value": {"stringValue": "min"}}]),
                dict(tf, asInt=str(s.maximum),
                     attributes=base_attrs + [{"key": "clio.stat", "value": {"stringValue": "max"}}]),
            ]}
        elif s.mtype == 4 and s.histogram:
            h = s.histogram
            bounds = [float(b) for b, _ in h.buckets if b != INT64_MAX]
            counts = [str(c) for _, c in h.buckets]
            if h.buckets and h.buckets[-1][0] != INT64_MAX:
                counts.append("0")  # OTLP requires len(bucketCounts) == len(explicitBounds)+1
            m["histogram"] = {
                "aggregationTemporality": "AGGREGATION_TEMPORALITY_CUMULATIVE",
                "dataPoints": [dict(tf, count=str(h.count), sum=float(h.total),
                                    bucketCounts=counts, explicitBounds=bounds,
                                    attributes=base_attrs)],
            }
        else:
            continue
        metrics.append(m)
    res_attrs = [{"key": "service.name", "value": {"stringValue": service_name}}]
    if cap.sessions:
        s0 = cap.sessions[-1]
        res_attrs.append({"key": "clio.build_id", "value": {"stringValue": s0.build_id.hex()}})
        res_attrs.append({"key": "clio.boot_id", "value": {"intValue": str(s0.boot_id)}})
    return {"resourceMetrics": [{
        "resource": {"attributes": res_attrs},
        "scopeMetrics": [{"scope": {"name": "clio", "version": "1"}, "metrics": metrics}],
    }]}


def validate_otlp_structure(doc: dict) -> List[str]:
    """Hand-checked subset of the OTLP/JSON mapping (used when protobuf bindings are absent)."""
    errs = []
    rms = doc.get("resourceMetrics")
    if not isinstance(rms, list):
        return ["resourceMetrics must be a list"]
    for rm in rms:
        for sm in rm.get("scopeMetrics", []):
            for m in sm.get("metrics", []):
                kinds = [k for k in ("sum", "gauge", "histogram") if k in m]
                if len(kinds) != 1:
                    errs.append(f"{m.get('name')}: exactly one data kind required")
                    continue
                for dp in m[kinds[0]].get("dataPoints", []):
                    if kinds[0] == "histogram":
                        if len(dp["bucketCounts"]) != len(dp["explicitBounds"]) + 1:
                            errs.append(f"{m['name']}: bucketCounts/explicitBounds length")
                        if not all(isinstance(c, str) for c in dp["bucketCounts"]):
                            errs.append(f"{m['name']}: uint64 values must be JSON strings")
                    elif not isinstance(dp.get("asInt"), str):
                        errs.append(f"{m['name']}: asInt must be a JSON string")
    return errs


def validate_otlp(doc: dict) -> Tuple[bool, str]:
    """Validate with opentelemetry-proto + protobuf json_format if installed."""
    try:
        from google.protobuf import json_format
        from opentelemetry.proto.collector.metrics.v1 import metrics_service_pb2
    except ImportError:
        errs = validate_otlp_structure(doc)
        return not errs, ("hand-checked structure (opentelemetry-proto not installed): "
                          + ("ok" if not errs else "; ".join(errs)))
    msg = metrics_service_pb2.ExportMetricsServiceRequest()
    try:
        json_format.Parse(json.dumps(doc), msg)
    except json_format.ParseError as exc:
        return False, f"protobuf json_format: {exc}"
    return True, "validated with opentelemetry-proto ExportMetricsServiceRequest (json_format)"
