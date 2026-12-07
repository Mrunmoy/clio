# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

import os
import shutil
import subprocess
import sys

import pytest

HOST_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_DIR = os.path.dirname(HOST_DIR)
if HOST_DIR not in sys.path:
    sys.path.insert(0, HOST_DIR)

from clio_tools import cli  # noqa: E402
from clio_tools.dictionary import extract_from_elf  # noqa: E402
from clio_tools.elf import ElfFile  # noqa: E402
from clio_tools.encoder import Domain, Site, build_elf, dictionary_blob  # noqa: E402
from clio_tools.wire import KIND_EVENT, KIND_LOG, KIND_METRIC, KIND_PROFILE, KIND_TRACE  # noqa: E402

BUILD_ID = bytes.fromhex("a1b2c3d4e5f60718293a4b5c6d7e8f9001122334")

LOG_LINK = Site(KIND_LOG, 2, "net", "link up speed={} duplex={}", "us", file="net.cpp", line=10)
LOG_TEMP = Site(KIND_LOG, 4, "sensor", "temperature {} out of range [{}, {}]", "fii",
                file="sensor.cpp", line=20)
LOG_ALL = Site(KIND_LOG, 5, "core", "b={} u={} i={} f={} d={} s={} B={} e={} p={} c={}",
               "buifdsBepc", file="core.cpp", line=30)
EVT_BOOT = Site(KIND_EVENT, 3, "core", "boot", "uu", fields="reason,count", file="core.cpp", line=40)
TRC_WORK = Site(KIND_TRACE, 2, "sched", "work", "", file="sched.cpp", line=50)
TRC_TICK = Site(KIND_TRACE, 2, "sched", "tick", "", fields="n", file="sched.cpp", line=51)
TRC_DEPTH = Site(KIND_TRACE, 2, "sched", "queue_depth", "", file="sched.cpp", line=52)
MET_RX = Site(KIND_METRIC, 2, "net", "rx_bytes", "", fields="By", file="net.cpp", line=60)
MET_TEMP = Site(KIND_METRIC, 2, "sensor", "temp", "", fields="Cel", file="sensor.cpp", line=61)
MET_LAT = Site(KIND_METRIC, 2, "net", "latency", "", fields="us", file="net.cpp", line=62)
MET_RANGE = Site(KIND_METRIC, 2, "net", "range", "", fields="1", file="net.cpp", line=63)
PROF_ISR = Site(KIND_PROFILE, 2, "core", "isr", "", file="core.cpp", line=70)
ALL_SITES = [LOG_LINK, LOG_TEMP, LOG_ALL, EVT_BOOT, TRC_WORK, TRC_TICK, TRC_DEPTH, MET_RX,
             MET_TEMP, MET_LAT, MET_RANGE, PROF_ISR]
DOMAIN_US = Domain(id=0, kind=1, sync=1, counter_bits=64, frequency_hz=1_000_000, uncertainty_ns=50)


def run_cli(argv, capsys):
    rc = cli.main([str(a) for a in argv])
    out, err = capsys.readouterr()
    return rc, out, err


@pytest.fixture
def clio(capsys):
    return lambda *argv: run_cli(argv, capsys)


@pytest.fixture
def fw(tmp_path):
    """A synthetic firmware ELF with a clio_dict section and its JSON dictionary."""
    blob = dictionary_blob(ALL_SITES + [LOG_LINK])  # duplicate site merges
    elf_path = tmp_path / "fw.elf"
    elf_path.write_bytes(build_elf([("clio_dict", 1, blob)], build_id=BUILD_ID))
    dict_path = tmp_path / "fw.events.json"
    extract_from_elf(ElfFile.from_path(str(elf_path))).save(str(dict_path))
    return elf_path, dict_path


def have(tool):
    return shutil.which(tool) is not None


def compile_c(tmp_path, source, out_name, compiler="gcc", flags=()):
    src = tmp_path / (out_name + ".c")
    src.write_text(source)
    out = tmp_path / out_name
    subprocess.run([compiler, *flags, "-o", str(out), str(src)], check=True,
                   capture_output=True, text=True)
    return out
