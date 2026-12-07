# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""`clio metrics` and `clio analyse`."""

import csv
import io
import json

import pytest

from conftest import BUILD_ID, DOMAIN_US, LOG_LINK, MET_LAT, MET_RANGE, MET_RX, MET_TEMP, PROF_ISR, TRC_WORK
from clio_tools.encoder import CaptureWriter, Domain
from clio_tools.metrics import INT64_MAX, Histogram, validate_otlp_structure

BUCKETS = [(10, 2), (100, 7), (1000, 0), (INT64_MAX, 1)]


def metrics_capture(tmp_path, realtime=False):
    w = CaptureWriter()
    dom = Domain(0, 2, 1, 64, 1_000_000_000) if realtime else DOMAIN_US
    w.session(build_id=BUILD_ID, domains=[dom])
    w.metric(MET_RX, 1, ("i", 100), ("u", 0), timestamp=1_700_000_000_000_000_000 if realtime else 5)
    w.metric(MET_RX, 1, ("i", 250), ("u", 0), timestamp=1_700_000_000_000_000_001 if realtime else 6)
    w.metric(MET_TEMP, 3, ("i", -5), ("u", 0), timestamp=7)
    w.metric(MET_TEMP, 3, ("i", 30), ("u", 1), timestamp=8)
    w.metric(MET_RANGE, 5, ("i", -3), ("i", 9), ("u", 4), timestamp=9)
    w.histogram(MET_LAT, 10, 900, BUCKETS, timestamp=10)
    w.metric(MET_LAT, 4, ("u", 1), ("i", 0), ("u", 2), ("i", 1))  # bucket_count lies
    p = tmp_path / "m.bin"
    p.write_bytes(w.bytes())
    return p


def reference_percentile(buckets, q):
    """Independent model: expand to a per-sample sequence of (lo, hi) intervals."""
    edges = []
    lo = None
    for hi, c in buckets:
        edges += [(lo, hi)] * c
        lo = hi
    rank = q * len(edges)
    idx = max(0, int(-(-rank // 1)) - 1)  # ceil(rank) - 1
    lo, hi = edges[idx]
    if hi == INT64_MAX or lo is None:
        return None
    first = sum(1 for e in edges[:idx] if e != (lo, hi))
    n = sum(1 for e in edges if e == (lo, hi))
    return lo + (rank - first) / n * (hi - lo)


@pytest.mark.parametrize("q", [0.25, 0.5, 0.75, 0.85, 0.9])
def test_percentile_estimate_matches_reference(q):
    h = Histogram(10, 0, BUCKETS)
    v, how = h.percentile(q)
    ref = reference_percentile(BUCKETS, q)
    if ref is None:
        assert v is None or "first bucket" in how
    else:
        assert v == pytest.approx(ref) and "estimate" in how


def test_percentile_edges_are_bounds_not_estimates():
    h = Histogram(10, 0, BUCKETS)
    assert h.percentile(0.1)[1].startswith("<= 10 (first bucket")
    assert h.percentile(0.99) == (None, "> 1000 (in overflow bucket; no upper bound)")
    assert Histogram(0, 0, [(INT64_MAX, 0)]).percentile(0.5) == (None, "no samples")


def test_histogram_validation():
    assert Histogram(10, 0, BUCKETS).validate() == []
    issues = Histogram(3, 0, [(5, 1), (5, 1)]).validate()
    assert "bucket bounds not strictly increasing" in issues
    assert "last bucket is not the INT64_MAX overflow bucket" in issues
    assert any("sum to 2" in i for i in issues)


def test_metrics_text(tmp_path, fw, clio):
    _, d = fw
    rc, out, err = clio("metrics", metrics_capture(tmp_path), "-d", d)
    assert rc == 0
    assert "rx_bytes [By] (counter, module net)" in out and "last: 250" in out
    assert "temp [Cel] (gauge" in out and "min: -5  max: 30" in out and "SATURATED" in out
    assert "range [1] (min_max" in out and "min: -3  max: 9  last count: 4" in out
    assert "percentiles (ESTIMATED from buckets)" in out and "p50=48.571" in out
    assert "histogram declares 2 buckets" in err
    rc, _, _ = clio("metrics", metrics_capture(tmp_path), "-d", d, "--strict")
    assert rc == 3


def test_metrics_json_and_csv(tmp_path, fw, clio):
    _, d = fw
    rc, out, _ = clio("metrics", metrics_capture(tmp_path), "-d", d, "--format", "json")
    doc = json.loads(out)
    lat = next(m for m in doc["metrics"] if m["name"] == "latency")
    assert lat["buckets"][-1] == {"le": None, "count": 1}
    assert lat["percentiles_estimated"]["p99"]["value"] is None
    assert len(doc["errors"]) == 1
    rc, out, _ = clio("metrics", metrics_capture(tmp_path), "-d", d, "--format", "csv")
    rows = list(csv.DictReader(io.StringIO(out)))
    rx = next(r for r in rows if r["name"] == "rx_bytes")
    assert rx["last"] == "250" and rx["samples"] == "2" and rx["event_id"] == f"0x{MET_RX.event_id:08x}"


@pytest.mark.parametrize("realtime", [False, True])
def test_otlp_json_validates_with_protobuf(tmp_path, fw, clio, realtime):
    pytest.importorskip("opentelemetry.proto.collector.metrics.v1.metrics_service_pb2")
    from google.protobuf import json_format
    from opentelemetry.proto.collector.metrics.v1 import metrics_service_pb2

    _, d = fw
    rc, out, err = clio("metrics", metrics_capture(tmp_path, realtime), "-d", d, "--format", "otlp-json")
    assert rc == 0 and "validated with opentelemetry-proto" in err
    doc = json.loads(out)
    msg = json_format.Parse(out, metrics_service_pb2.ExportMetricsServiceRequest())
    ms = {m.name: m for m in msg.resource_metrics[0].scope_metrics[0].metrics}
    assert ms["rx_bytes"].sum.is_monotonic and ms["rx_bytes"].sum.data_points[0].as_int == 250
    assert ms["temp"].gauge.data_points[0].as_int == 30
    h = ms["latency"].histogram.data_points[0]
    assert list(h.explicit_bounds) == [10.0, 100.0, 1000.0]
    assert list(h.bucket_counts) == [2, 7, 0, 1] and h.count == 10 and h.sum == 900.0
    assert len(ms["range"].gauge.data_points) == 2
    rx_dp = ms["rx_bytes"].sum.data_points[0]
    if realtime:
        assert rx_dp.time_unix_nano == 1_700_000_000_000_000_001
    else:
        assert rx_dp.time_unix_nano == 0  # never invented
        attrs = {a.key: a.value.int_value for a in rx_dp.attributes}
        assert attrs["clio.timestamp_ticks"] == 6
    assert validate_otlp_structure(doc) == []


def test_otlp_structure_validator_catches_errors():
    bad = {"resourceMetrics": [{"scopeMetrics": [{"metrics": [
        {"name": "a", "gauge": {"dataPoints": [{"asInt": 5}]}},
        {"name": "b", "histogram": {"dataPoints": [{"bucketCounts": ["1"], "explicitBounds": [1.0]}]}},
        {"name": "c"}]}]}]}
    errs = validate_otlp_structure(bad)
    assert len(errs) == 3


# --- analyse -----------------------------------------------------------------------------------


def lossy_capture(tmp_path, reported, dropped=3, counter_bits=64, extra=None):
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[Domain(0, 1, 1, counter_bits, 1000)])
    w.emit(LOG_LINK, 1, "a", timestamp=10)
    w.skip(dropped)
    w.emit(LOG_LINK, 2, "b", timestamp=20)
    w.trace(TRC_WORK, 1, ("u", 1), ("u", 0), timestamp=30, core=0)
    w.trace(TRC_WORK, 2, ("u", 7), timestamp=31, core=0)
    w.profile(PROF_ISR, 1, 10, 500, 400, 90, timestamp=32)
    w.loss(reported, timestamp=40)
    if extra:
        extra(w)
    p = tmp_path / "a.bin"
    p.write_bytes(w.bytes())
    return p


def test_analyse_reconciles_logger_basis(tmp_path, fw, clio):
    _, d = fw
    rc, out, _ = clio("analyse", lossy_capture(tmp_path, [(3, 3), (4, 1)]), "-d", d, "--format", "json")
    rep = json.loads(out)
    assert rep["by_kind"] == {"session": 1, "log": 2, "trace": 2, "profile": 1, "loss": 1}
    assert rep["by_module"]["net"] == 2 and rep["by_level"]["INFO"] >= 2
    (loss,) = rep["loss"]
    assert loss["observed_missing_sequences"] == 3 and loss["reported_loss_logger_basis"] == 3
    assert loss["reconciles"] and rep["loss_reconciles"]
    assert rep["spans"] == {"incomplete": 1, "end_without_begin": 1}


def test_analyse_ring_basis_and_mismatch(tmp_path, fw, clio):
    _, d = fw
    rc, out, _ = clio("analyse", lossy_capture(tmp_path, [(1, 2), (2, 1)]), "-d", d, "--format", "json")
    assert json.loads(out)["loss"][0]["basis"].startswith("ring")
    rc, out, _ = clio("analyse", lossy_capture(tmp_path, [(3, 1)]), "-d", d)
    assert "DOES NOT RECONCILE" in out and "observed 3 missing" in out
    rc, _, _ = clio("analyse", lossy_capture(tmp_path, [(3, 1)]), "-d", d, "--strict")
    assert rc == 3


def test_analyse_saturated_counter_is_lower_bound(tmp_path, fw, clio):
    _, d = fw
    rc, out, _ = clio("analyse", lossy_capture(tmp_path, [(3, 0xFFFFFFFF)], dropped=0), "-d", d,
                      "--format", "json")
    loss = json.loads(out)["loss"][0]
    assert loss["saturated"] == ["logger_dropped"] and "lower bound" in loss["basis"]


def test_analyse_timestamp_anomalies(tmp_path, fw, clio):
    _, d = fw

    def extra(w):
        w.emit(LOG_LINK, 3, "c", timestamp=65000)
        w.emit(LOG_LINK, 4, "d", timestamp=100)  # 16-bit rollover
        w.emit(LOG_LINK, 5, "e", timestamp=90)  # small step back: anomaly
        w.emit(LOG_LINK, 6, "f", timestamp=70000)  # wider than 16 bits

    rc, out, _ = clio("analyse", lossy_capture(tmp_path, [(3, 3)], counter_bits=16, extra=extra),
                      "-d", d, "--format", "json")
    ts = json.loads(out)["timestamps"]
    assert ts["rollovers"] == [{"session": 0, "domain": 0, "count": 1}]
    assert ts["non_monotonic_count"] == 1 and ts["non_monotonic"][0]["ticks"] == 90
    assert len(ts["out_of_range_for_counter_bits"]) == 1
    assert ts["records_without_timestamp"] == 1


def test_analyse_counts_corruption_and_text(tmp_path, fw, clio):
    _, d = fw
    p = lossy_capture(tmp_path, [(3, 3)])
    p.write_bytes(p.read_bytes() + b"\x03\xff\xff\x00" + b"\x02\x01")
    rc, out, _ = clio("analyse", p, "-d", d)
    assert "corrupted: 1" in out and "incomplete tail bytes: 2" in out
    assert "RECONCILES" in out and "1 incomplete" in out
    rc, out, _ = clio("analyze", p)  # alias, dictionary optional
    assert rc == 0 and "mod" in out
