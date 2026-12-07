#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Compile-time elimination acceptance test (docs/ELIMINATION.md).

Builds the same application (app.cpp) as an uninstrumented baseline and under several Clio
configurations, for the host (GCC -O0/-O2, Clang -O0/-O2) and for Cortex-M4 (arm-none-eabi
-O0/-Os), then checks argument evaluation, strings, dictionary entries, undefined Clio symbols,
generated code against the baseline, and sizes. Exit status is non-zero on any violation.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
INCLUDES = [ROOT / "src" / m / "include" for m in ("core", "buffer", "log", "trace", "profile")]
LIB_SOURCES = [
    ROOT / "src/core/core.cpp", ROOT / "src/core/wire.cpp", ROOT / "src/log/logger.cpp",
    *sorted((ROOT / "src/trace").glob("*.cpp")),
    *[p for p in sorted((ROOT / "src/profile").glob("*.cpp")) if p.name != "host_clock.cpp"],
]

LEVELS = ["TRACE", "DEBUG", "INFO", "NOTICE", "WARNING", "ERROR", "CRITICAL", "ALERT", "EMERGENCY", "OFF"]


def config_header(enable=True, default_level="TRACE", modules=None, typecheck=True,
                  default_trace=True, default_profile=True) -> str:
    lines = ["#pragma once", f"#define CLIO_ENABLE {int(enable)}",
             f"#define CLIO_DEFAULT_LOG_LEVEL {LEVELS.index(default_level)}",
             f"#define CLIO_DISABLED_TYPECHECK {int(typecheck)}",
             f"#define CLIO_DEFAULT_TRACE {int(default_trace)}",
             f"#define CLIO_DEFAULT_PROFILE {int(default_profile)}"]
    for idx, (name, spec) in enumerate((modules or {}).items(), start=1):
        lines += [f"#define CLIO_MOD_REG_{name} 1", f"#define CLIO_MOD_IDX_{name} {idx}"]
        lvl = LEVELS.index(spec.get("level", "INFO"))
        lines += [f"#define CLIO_MOD_LOG_{name}_{l} 1" for l in range(lvl, 9)]
        for feat in ("TRACE", "PROFILE", "METRICS"):
            if spec.get(feat.lower(), True):
                lines.append(f"#define CLIO_MOD_{feat}_{name} 1")
    return "\n".join(lines) + "\n"


# name: (config or None for baseline, expected side effects, strings that must be present,
#        strings that must be absent)
ALL = ["ELIMSTR storage debug", "ELIMSTR storage error", "ELIMSTR network warning",
       "ELIMSTR network error", "elimstr_event_write", "elimstr_loop_step", "elim_work_scope",
       "elim_work_profile"]
VARIANTS = {
    "baseline": (None, 0, [], ALL),
    "disabled": (config_header(enable=False), 0, [], ALL),
    "disabled_untyped": (config_header(enable=False, typecheck=False), 0, [], ALL),
    "selective_modules": (config_header(default_level="OFF", default_trace=False, default_profile=False,
                                        modules={"storage": {"level": "DEBUG", "trace": True, "profile": False},
                                                 "network": {"level": "OFF", "trace": False, "profile": False}}),
                          2, ["ELIMSTR storage debug", "ELIMSTR storage error", "elimstr_event_write",
                              "elimstr_loop_step"],
                          ["ELIMSTR network warning", "ELIMSTR network error", "elim_work_scope",
                           "elim_work_profile"]),
    "selective_levels": (config_header(default_level="ERROR", default_trace=False, default_profile=False),
                         2, ["ELIMSTR storage error", "ELIMSTR network error"],
                         ["ELIMSTR storage debug", "ELIMSTR network warning", "elimstr_event_write",
                          "elimstr_loop_step", "elim_work_scope", "elim_work_profile"]),
    "runtime_filter": (config_header(), 2, ALL, []),
    "full": (config_header(), 4, ALL, []),
}

TOOLCHAINS = {
    "gcc": {"cxx": "g++", "objdump": "objdump", "size": "size", "nm": "nm", "flags": [], "run": True},
    "clang": {"cxx": "clang++", "objdump": "objdump", "size": "size", "nm": "nm", "flags": [], "run": True},
    "arm-m4": {"cxx": "arm-none-eabi-g++", "objdump": "arm-none-eabi-objdump", "size": "arm-none-eabi-size",
               "nm": "arm-none-eabi-nm",
               "flags": ["-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16", "-mfloat-abi=hard"], "run": False},
}
OPTS = {"gcc": ["-O0", "-O2"], "clang": ["-O0", "-O2"], "arm-m4": ["-O0", "-Os"]}
COMMON = ["-std=c++20", "-fno-exceptions", "-fno-rtti", "-ffunction-sections", "-fdata-sections",
          "-Wall", "-Wextra", "-Werror"]


def run(cmd, **kw):
    cmd = [str(c) for c in cmd]
    res = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if res.returncode != 0:
        sys.stderr.write(" ".join(cmd) + "\n" + res.stdout + res.stderr)
        raise SystemExit(2)
    return res


def function_body(objdump: str, obj: Path, func: str) -> list[str]:
    out = run([objdump, "-d", "--no-show-raw-insn", f"--disassemble={func}", obj]).stdout
    body = []
    for line in out.splitlines():
        m = re.match(r"^\s+[0-9a-f]+:\s+(.*)$", line)
        if m:
            ins = re.sub(r"\s+", " ", m.group(1).split("<")[0].split("@")[0]).strip()
            ins = re.sub(r"\b[0-9a-f]{3,}\b", "ADDR", ins)  # absolute addresses / branch targets
            body.append(ins)
    return body


def section_sizes(size_tool: str, obj: Path) -> dict[str, int]:
    out = run([size_tool, "-A", obj]).stdout
    sizes = {}
    for line in out.splitlines()[2:]:
        parts = line.split()
        if len(parts) >= 2 and parts[1].isdigit():
            sizes[parts[0]] = sizes.get(parts[0], 0) + int(parts[1])
    return sizes


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(ROOT / "build" / "elimination"))
    ap.add_argument("--json", help="write the measurement table as JSON")
    args = ap.parse_args()
    out = Path(args.out)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    failures: list[str] = []
    table = []

    for tc_name, tc in TOOLCHAINS.items():
        if shutil.which(tc["cxx"]) is None:
            print(f"SKIP toolchain {tc_name}: {tc['cxx']} not found")
            continue
        for opt in OPTS[tc_name]:
            bodies = {}
            for vname, (cfg, expect_fx, present, absent) in VARIANTS.items():
                d = out / f"{tc_name}{opt}" / vname
                d.mkdir(parents=True)
                defs = []
                if cfg is None:
                    defs.append("-DELIM_BASELINE=1")
                else:
                    (d / "clio_generated_config.h").write_text(cfg)
                    defs += ["-DELIM_BASELINE=0", f"-I{d}"]
                if vname == "runtime_filter":
                    defs.append("-DELIM_RUNTIME_FILTER=1")
                incs = [f"-I{p}" for p in INCLUDES]
                flags = tc["flags"] + COMMON + [opt] + defs + incs
                obj = d / "app.o"
                run([tc["cxx"], *flags, "-c", HERE / "app.cpp", "-o", obj])
                tag = f"[{tc_name} {opt} {vname}]"

                strings = run(["strings", "-a", obj]).stdout
                for s in present:
                    if s not in strings:
                        failures.append(f"{tag} expected string missing: {s}")
                for s in absent:
                    if s in strings:
                        failures.append(f"{tag} disabled string retained: {s}")
                undefined = [l.split()[-1] for l in run([tc["nm"], "-u", "-C", obj]).stdout.splitlines()]
                clio_undef = [u for u in undefined if "clio" in u]
                sizes = section_sizes(tc["size"], obj)
                dict_bytes = sizes.get("clio_dict", 0)
                if cfg is None or "disabled" in vname:
                    if clio_undef:
                        failures.append(f"{tag} references Clio symbols: {clio_undef}")
                    if dict_bytes:
                        failures.append(f"{tag} has a clio_dict section ({dict_bytes} bytes)")
                text = sum(v for k, v in sizes.items() if k.startswith(".text"))
                rodata = sum(v for k, v in sizes.items() if k.startswith(".rodata"))
                data = sum(v for k, v in sizes.items() if k.startswith((".data", ".bss")))
                bodies[vname] = function_body(tc["objdump"], obj, "elim_work")
                row = {"toolchain": tc_name, "opt": opt, "variant": vname, "text": text,
                       "rodata": rodata, "data_bss": data, "clio_dict": dict_bytes,
                       "elim_work_insns": len(bodies[vname]), "clio_undefined": len(clio_undef)}

                if tc["run"]:
                    exe = d / "app"
                    srcs = [HERE / "main.cpp", obj] + ([] if cfg is None or "disabled" in vname else LIB_SOURCES)
                    run([tc["cxx"], *[f for f in flags if f != "-Werror"], *srcs, "-o", exe])
                    res = subprocess.run([exe], capture_output=True, text=True)
                    m = re.search(r"side_effects=(\d+)", res.stdout)
                    fx = int(m.group(1)) if m else -1
                    row["side_effects"] = fx
                    if res.returncode != 0:
                        failures.append(f"{tag} wrong result: {res.stdout.strip()}")
                    if fx != expect_fx:
                        failures.append(f"{tag} evaluated {fx} instrumentation arguments, expected {expect_fx}")
                table.append(row)

            for v in ("disabled", "disabled_untyped"):
                if bodies[v] != bodies["baseline"]:
                    failures.append(f"[{tc_name} {opt}] elim_work code differs between baseline and {v}")

    print(f"{'toolchain':8} {'opt':4} {'variant':18} {'text':>6} {'rodata':>6} {'data':>5} {'dict':>5} {'insns':>5} {'fx':>3}")
    for r in table:
        print(f"{r['toolchain']:8} {r['opt']:4} {r['variant']:18} {r['text']:6} {r['rodata']:6} "
              f"{r['data_bss']:5} {r['clio_dict']:5} {r['elim_work_insns']:5} {str(r.get('side_effects', '-')):>3}")
    if args.json:
        Path(args.json).write_text(json.dumps(table, indent=1))
    if failures:
        print("\nFAILURES:")
        for f in failures:
            print("  " + f)
        return 1
    print("\nall elimination checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
