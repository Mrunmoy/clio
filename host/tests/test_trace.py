# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""`clio trace`: Chrome JSON validated with Perfetto TraceProcessor, CTF with babeltrace2."""

import json
import shutil
import subprocess

import pytest

from conftest import BUILD_ID, DOMAIN_US, LOG_LINK, MET_TEMP, TRC_DEPTH, TRC_TICK, TRC_WORK
from clio_tools.encoder import CaptureWriter, Domain


def scenario():
    """Two cores; ticks are microseconds (1 MHz)."""
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[DOMAIN_US])
    t = lambda us, **kw: dict(timestamp=us, **kw)  # noqa: E731
    w.trace(TRC_WORK, 18, ("u", 1), ("s", "idle"), ("u", 0), **t(0, core=0, context=1))
    w.trace(TRC_WORK, 18, ("u", 2), ("s", "net"), ("u", 3), **t(1, core=0, context=1))
    w.trace(TRC_WORK, 16, ("u", 2), **t(10, core=0, context=2))
    w.trace(TRC_WORK, 1, ("u", 100), ("u", 0), **t(20, core=0, context=2))
    w.trace(TRC_WORK, 1, ("u", 101), ("u", 100), **t(25, core=0, context=2))
    w.trace(TRC_WORK, 20, ("u", 5), **t(30, core=0, context=2, interrupt=True))
    w.trace(TRC_WORK, 21, ("u", 5), **t(34, core=0, context=2, interrupt=True))
    w.trace(TRC_WORK, 2, ("u", 101), **t(45, core=0, context=2))
    w.trace(TRC_WORK, 2, ("u", 100), **t(70, core=0, context=2))
    w.trace(TRC_WORK, 17, ("u", 2), ("u", 1), **t(80, core=0, context=2))
    w.trace(TRC_TICK, 3, ("u", 42), **t(81, core=1, context=7))
    w.trace(TRC_DEPTH, 4, ("i", 3), **t(82, core=1, context=7))
    w.trace(TRC_DEPTH, 4, ("i", -1), **t(90, core=1, context=7))
    w.trace(TRC_WORK, 5, ("u", 9), **t(83, core=1, context=7))
    w.trace(TRC_WORK, 6, ("u", 9), **t(95, core=1, context=7))
    w.trace(TRC_WORK, 28, ("u", 1), ("u", 77), ("u", 512), **t(84, core=1, context=7))
    w.trace(TRC_WORK, 29, ("u", 1), ("u", 77), ("u", 0), **t(99, core=1, context=7))
    w.trace(TRC_WORK, 1, ("u", 200), ("u", 0), **t(100, core=1, context=7))  # never ends
    w.trace(TRC_WORK, 16, ("u", 1), **t(110, core=0, context=1))  # never switched out
    w.trace(TRC_WORK, 24, ("u", 3), **t(111, core=1, context=7))
    w.emit(LOG_LINK, 10, "full", **t(112, core=1, context=7))
    w.metric(MET_TEMP, 3, ("i", 25), ("u", 0), **t(113, core=1))
    w.trace(TRC_WORK, 2, ("u", 999), **t(114, core=1, context=7))  # end without begin
    w.emit(LOG_LINK, 11, "full")  # no timestamp: skipped
    return w


@pytest.fixture
def capture(tmp_path):
    p = tmp_path / "cap.bin"
    p.write_bytes(scenario().bytes())
    return p


def tp_query(path, sql):
    tpmod = pytest.importorskip("perfetto.trace_processor")
    try:
        tp = tpmod.TraceProcessor(trace=str(path))
    except Exception as exc:  # binary download may be unavailable offline
        pytest.skip(f"perfetto TraceProcessor unavailable: {exc}")
    try:
        return [r.__dict__ for r in tp.query(sql)]
    finally:
        tp.close()


def test_chrome_export_loads_in_perfetto(tmp_path, fw, clio, capture):
    _, d = fw
    out = tmp_path / "trace.json"
    rc, _, err = clio("trace", capture, "-d", d, "--format", "chrome", "-o", out)
    assert rc == 0, err
    doc = json.loads(out.read_text())
    assert doc["otherData"]["skipped_records_without_timestamp"] == 2  # session + one log
    assert doc["otherData"]["incomplete"] == 2 and doc["otherData"]["orphan_ends"] == 1
    phases = {e["ph"] for e in doc["traceEvents"]}
    assert {"B", "E", "X", "i", "C", "b", "e", "M"} <= phases

    rows = tp_query(out, "select s.name as name, s.ts as ts, s.dur as dur, s.depth as depth "
                         "from slice s order by s.ts, s.depth")
    spans = {(r["name"], r["ts"]): r for r in rows}
    # Chrome ts is microseconds; trace processor reports nanoseconds.
    assert spans[("work", 20_000)]["dur"] == 50_000
    assert spans[("work", 25_000)]["dur"] == 20_000 and spans[("work", 25_000)]["depth"] == 1
    assert spans[("IRQ 5", 30_000)]["dur"] == 4_000
    assert spans[("task net", 10_000)]["dur"] == 70_000
    # incomplete spans stay open-ended: no invented end time
    assert spans[("work", 100_000)]["dur"] == -1
    assert spans[("task idle", 110_000)]["dur"] == -1
    assert spans[("work", 83_000)]["dur"] == 12_000  # async begin/end
    assert spans[("DMA ch1", 84_000)]["dur"] == 15_000
    assert spans[("tick", 81_000)]["dur"] == 0
    assert any(r["name"].startswith("link up speed=10") for r in rows)

    incomplete = tp_query(out, "select count(*) as n from slice s join args a using(arg_set_id) "
                               "where a.key = 'args.clio.incomplete'")
    assert incomplete[0]["n"] == 2

    counters = tp_query(out, "select t.name as name, c.ts as ts, c.value as value from counter c "
                             "join counter_track t on c.track_id = t.id order by c.ts")
    vals = [(r["name"], r["ts"], r["value"]) for r in counters]
    assert ("queue_depth value", 82_000, 3.0) in vals and ("queue_depth value", 90_000, -1.0) in vals
    assert ("temp value", 113_000, 25.0) in vals

    threads = tp_query(out, "select name from thread where name is not null")
    names = {r["name"] for r in threads}
    assert {"core 0 scheduler", "IRQ 5", "net"} <= names


def test_ctf_export_reads_in_babeltrace2(tmp_path, fw, clio, capture):
    if not shutil.which("babeltrace2"):
        pytest.skip("babeltrace2 not installed")
    _, d = fw
    out = tmp_path / "ctf"
    rc, _, err = clio("trace", capture, "-d", d, "--format", "ctf", "-o", out)
    assert rc == 0, err
    assert sorted(p.name for p in out.iterdir()) == ["metadata", "stream_core0", "stream_core1"]
    res = subprocess.run(["babeltrace2", "--clock-gmt", str(out)], capture_output=True, text=True, timeout=60)
    assert res.returncode == 0, res.stderr
    lines = res.stdout.splitlines()
    assert len(lines) == len(scenario().records) - 2  # session and untimestamped log skipped
    assert sum(" clio:span_begin:" in l for l in lines) == 3
    assert sum(" clio:task_switch_in:" in l for l in lines) == 2
    first_create = next(l for l in lines if "clio:task_create" in l)
    assert 'name = "idle"' in first_create and "task_id = 1" in first_create
    assert "priority = 0" in first_create
    begin = next(l for l in lines if "clio:span_begin" in l and "span_id = 101" in l)
    assert "parent_span_id = 100" in begin and 'tracepoint = "work"' in begin
    assert begin.startswith("[00:00:00.000025000]")
    log = next(l for l in lines if "clio:log" in l)
    assert 'message = "link up speed=10 duplex=full"' in log and "cpu_id = 1" in log
    counter = next(l for l in lines if "clio:counter" in l)
    assert "value = 3" in counter
    # timestamps are non-decreasing within each stream
    for core in ("cpu_id = 0", "cpu_id = 1"):
        ts = [l[1:20] for l in lines if core in l]
        assert ts == sorted(ts)


def test_ctf_unknown_frequency_is_labelled(tmp_path, fw, clio):
    if not shutil.which("babeltrace2"):
        pytest.skip("babeltrace2 not installed")
    _, d = fw
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[Domain(0, 0, 3, 64, 0)])
    w.trace(TRC_TICK, 3, ("u", 1), timestamp=5)
    p = tmp_path / "c.bin"
    p.write_bytes(w.bytes())
    rc, _, err = clio("trace", p, "-d", d, "--format", "ctf", "-o", tmp_path / "ctf")
    assert rc == 0 and "RAW TICKS" in err
    meta = (tmp_path / "ctf" / "metadata").read_text()
    assert "RAW TICKS" in meta and "freq = 1000000000;" in meta
    res = subprocess.run(["babeltrace2", str(tmp_path / "ctf")], capture_output=True, text=True)
    assert res.returncode == 0 and len(res.stdout.splitlines()) == 1


def test_trace_without_timestamps_or_session(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    w.trace(TRC_TICK, 3, ("u", 1))
    p = tmp_path / "c.bin"
    p.write_bytes(w.bytes())
    out = tmp_path / "t.json"
    rc, _, err = clio("trace", p, "-d", d, "-o", out)
    assert rc == 0
    doc = json.loads(out.read_text())
    assert [e for e in doc["traceEvents"] if e["ph"] != "M"] == []
    assert doc["otherData"]["skipped_records_without_timestamp"] == 1


def test_trace_other_domain_skipped(tmp_path, fw, clio):
    _, d = fw
    w = CaptureWriter()
    w.session(build_id=BUILD_ID, domains=[DOMAIN_US, Domain(1, 1, 1, 64, 1000)])
    w.trace(TRC_TICK, 3, ("u", 1), timestamp=5, clock_domain=0)
    w.trace(TRC_TICK, 3, ("u", 2), timestamp=5, clock_domain=1)
    p = tmp_path / "c.bin"
    p.write_bytes(w.bytes())
    out = tmp_path / "t.json"
    rc, _, _ = clio("trace", p, "-d", d, "-o", out, "--domain", "1")
    doc = json.loads(out.read_text())
    inst = [e for e in doc["traceEvents"] if e["ph"] == "i"]
    assert [e["args"]["n"] for e in inst] == [2] and inst[0]["ts"] == 5000.0
    assert doc["otherData"]["skipped_records_other_clock_domain"] == 1


def test_ctf_requires_output_dir(tmp_path, fw, clio, capture):
    _, d = fw
    rc, _, err = clio("trace", capture, "-d", d, "--format", "ctf")
    assert rc == 1 and "needs a directory" in err


def test_trace_needs_dictionary_argument(capture, clio):
    with pytest.raises(SystemExit):
        clio("trace", capture)
