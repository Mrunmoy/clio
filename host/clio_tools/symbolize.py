# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Address symbolication through binutils addr2line or llvm-symbolizer."""

from __future__ import annotations

import json
import shutil
import subprocess
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence


class SymbolizerError(RuntimeError):
    pass


@dataclass
class Frame:
    function: str
    location: str  # "file:line" or "??:?"
    inlined: bool = False  # True for frames that were inlined into the next one

    def __str__(self) -> str:
        loc = "<unknown>" if self.location.startswith("??") else self.location
        return f"{self.function} at {loc}" + (" (inlined)" if self.inlined else "")


def parse_addr2line(output: str, addresses: Sequence[int]) -> Dict[int, List[Frame]]:
    """Parse `addr2line -fiaC` output: per address an echo line "0x...", then pairs of
    (function, file:line); with -i the innermost inlined frame comes first."""
    result: Dict[int, List[Frame]] = {}
    current: Optional[int] = None
    lines = [l.rstrip("\r") for l in output.split("\n")]
    i = 0
    while i < len(lines):
        line = lines[i].strip()
        if not line:
            i += 1
            continue
        if line.startswith("0x"):
            try:
                current = int(line, 16)
            except ValueError:
                current = None
            if current is not None:
                result.setdefault(current, [])
            i += 1
            continue
        func = line
        loc = lines[i + 1].strip() if i + 1 < len(lines) else "??:?"
        i += 2
        if current is not None:
            result[current].append(Frame(func, loc))
    for frames in result.values():
        for f in frames[:-1]:
            f.inlined = True
    # addr2line echoes addresses zero-padded; map back to the requested values.
    out = {}
    for a in addresses:
        out[a] = result.get(a, [])
    return out


def parse_llvm_symbolizer_json(output: str) -> Dict[int, List[Frame]]:
    """Accepts one JSON array, or one JSON object per line (both occur across versions)."""
    out: Dict[int, List[Frame]] = {}
    objs = []
    for line in output.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            obj = json.loads(line)
        except json.JSONDecodeError:
            continue
        objs.extend(obj if isinstance(obj, list) else [obj])
    for obj in objs:
        if not isinstance(obj, dict):
            continue
        try:
            addr = int(obj.get("Address", "0"), 16)
        except (TypeError, ValueError):
            continue
        frames = []
        for s in obj.get("Symbol", []):
            fn = s.get("FunctionName") or "??"
            file = s.get("FileName") or "??"
            line_no = s.get("Line", 0)
            frames.append(Frame(fn, f"{file}:{line_no}" if file != "??" else "??:?"))
        for f in frames[:-1]:
            f.inlined = True
        out[addr] = frames
    return out


class Symbolizer:
    def __init__(self, elf_path: str, toolchain_prefix: str = "", tool: str = "auto",
                 runner=subprocess.run):
        self.elf_path = elf_path
        self.runner = runner
        self.tool = tool
        self.command: Optional[str] = None
        candidates = []
        if tool in ("auto", "addr2line"):
            candidates.append(("addr2line", f"{toolchain_prefix}addr2line"))
        if tool in ("auto", "llvm-symbolizer"):
            candidates.append(("llvm-symbolizer", "llvm-symbolizer"))
        for kind, exe in candidates:
            path = shutil.which(exe)
            if path:
                self.kind, self.command = kind, path
                break
        if self.command is None:
            tried = ", ".join(exe for _, exe in candidates)
            raise SymbolizerError(
                f"no symbolizer found (tried {tried}); install the toolchain or pass "
                "--toolchain-prefix / --symbolizer"
            )

    def lookup(self, addresses: Sequence[int]) -> Dict[int, List[Frame]]:
        addresses = list(dict.fromkeys(addresses))
        if not addresses:
            return {}
        if self.kind == "addr2line":
            cmd = [self.command, "-fiaC", "-e", self.elf_path] + [f"0x{a:x}" for a in addresses]
        else:
            cmd = [self.command, "--obj", self.elf_path, "--inlines", "--demangle",
                   "--functions=linkage", "--output-style=JSON"] + [f"0x{a:x}" for a in addresses]
        try:
            proc = self.runner(cmd, capture_output=True, text=True, timeout=60)
        except FileNotFoundError as exc:
            raise SymbolizerError(f"{cmd[0]} not found") from exc
        except subprocess.TimeoutExpired as exc:
            raise SymbolizerError(f"{cmd[0]} timed out") from exc
        if proc.returncode != 0:
            raise SymbolizerError(f"{cmd[0]} failed: {proc.stderr.strip()}")
        if self.kind == "addr2line":
            return parse_addr2line(proc.stdout, addresses)
        parsed = parse_llvm_symbolizer_json(proc.stdout)
        return {a: parsed.get(a, []) for a in addresses}
