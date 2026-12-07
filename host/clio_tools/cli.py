# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""`clio` command line."""

from __future__ import annotations

import argparse
import functools
import json
import os
import sys
from typing import List, Optional

from . import __version__
from .analyse import analyse, format_text as analyse_text
from .crash import (
    CrashError,
    all_lookup_addresses,
    check_elf,
    format_json as crash_json,
    format_report,
    load_crashes,
)
from .dictionary import Dictionary, DictionaryError, extract_from_elf
from .elf import ElfError, ElfFile
from .flight import (
    FlightError,
    format_text as flight_text,
    parse_flight_image,
    to_json as flight_json,
)
from .journal import (
    JournalError,
    export_capture_bytes,
    format_text as journal_text,
    parse_journal_image,
    to_json as journal_json,
)
from .metrics import format_text as metrics_text
from .metrics import summarise, to_csv, to_json, to_otlp, validate_otlp
from .model import CaptureError, check_build_id, load_capture, read_file
from .render import json_record, render, text_line
from .symbolize import Symbolizer, SymbolizerError
from .trace_export import ExportError, to_chrome, to_ctf

EXIT_OK = 0
EXIT_ERROR = 1
EXIT_PROBLEMS = 3  # --strict: input decoded but had problems


class CliError(Exception):
    pass


def _write_out(path: Optional[str], text: str) -> None:
    if path in (None, "-"):
        sys.stdout.write(text)
        return
    try:
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
    except OSError as exc:
        raise CliError(f"{path}: cannot write: {exc.strerror}") from exc


def _warn(msg: str) -> None:
    print(f"clio: warning: {msg}", file=sys.stderr)


def _load_dict(path: Optional[str]) -> Optional[Dictionary]:
    return Dictionary.load(path) if path else None


def _load_capture(args, dictionary: Optional[Dictionary]):
    cap = load_capture(read_file(args.capture), reorder_window=args.reorder_window)
    if dictionary is not None:
        for w in check_build_id(cap, dictionary, args.allow_mismatch):
            _warn(w)
    return cap


# --- dict ----------------------------------------------------------------------------------------


def cmd_dict(args) -> int:
    elf = ElfFile.from_path(args.elf)
    d = extract_from_elf(elf, verify=not args.no_verify)
    for w in d.warnings:
        _warn(w)
    out = args.output or (os.path.splitext(args.elf)[0] + ".events.json")
    d.save(out)
    print(f"{len(d.entries)} dictionary entries, build id "
          f"{d.build_id.hex() if d.build_id else '(none)'} -> {out}", file=sys.stderr)
    return EXIT_OK


# --- decode --------------------------------------------------------------------------------------


def cmd_decode(args) -> int:
    dictionary = _load_dict(args.dictionary)
    if args.elf and dictionary is not None:
        bid = ElfFile.from_path(args.elf).build_id()
        if bid is not None and dictionary.build_id is not None and bid != dictionary.build_id:
            msg = (f"ELF build id {bid.hex()} differs from dictionary build id "
                   f"{dictionary.build_id.hex()}")
            if not args.allow_mismatch:
                raise CliError(msg)
            _warn(msg)
    elif args.elf:
        dictionary = extract_from_elf(ElfFile.from_path(args.elf))
    cap = _load_capture(args, dictionary)
    problems = 0
    if args.format == "json":
        recs = []
        for e in cap.entries:
            r = render(e, dictionary)
            problems += bool(r.issues)
            recs.append(json_record(e, dictionary, r))
        doc = {
            "sessions": [s.to_json() for s in cap.sessions],
            "records": recs,
            "stream": cap.stats.as_dict(),
            "corrupted_frames": [{"offset": o, "error": m} for o, m in cap.errors],
            "gaps": [{"session": g.session, "first": g.first_missing & 0xFFFFFFFF,
                      "last": g.last_missing & 0xFFFFFFFF, "count": g.count} for g in cap.gaps],
            "duplicates": cap.duplicates,
            "late": cap.late,
        }
        _write_out(args.output, json.dumps(doc, indent=1) + "\n")
    else:
        lines = []
        if not cap.sessions:
            lines.append("# no session record: timestamps shown as raw ticks, no time base")
        gap_at = {}
        for g in cap.gaps:
            gap_at.setdefault((g.session, g.first_missing & 0xFFFFFFFF), g)
        for e in cap.entries:
            r = render(e, dictionary)
            problems += bool(r.issues)
            lines.append(text_line(e, dictionary, r))
        for o, m in cap.errors:
            lines.append(f"# corrupted frame at offset {o}: {m}")
        for g in cap.gaps:
            lines.append(f"# gap: session {g.session}: {g.count} record(s) missing, sequence "
                         f"{g.first_missing & 0xFFFFFFFF}..{g.last_missing & 0xFFFFFFFF}")
        st = cap.stats
        lines.append(f"# {len(cap.entries)} records, {st.corrupted} corrupted frames, "
                     f"{sum(g.count for g in cap.gaps)} missing (sequence gaps), "
                     f"{cap.duplicates} duplicates" +
                     (f", {st.incomplete_tail} trailing bytes without delimiter"
                      if st.incomplete_tail else ""))
        _write_out(args.output, "\n".join(lines) + "\n")
    problems += cap.stats.corrupted + len(cap.gaps) + len(cap.session_errors)
    return EXIT_PROBLEMS if args.strict and problems else EXIT_OK


# --- crash ---------------------------------------------------------------------------------------


def _crash_items(recs, elf: Optional[ElfFile], symbolizer: Optional[Symbolizer],
                 allow_mismatch: bool):
    out = []
    for rec in recs:
        warnings = []
        if elf is not None:
            warnings = check_elf(rec, elf, allow_mismatch)
        symbols = None
        if symbolizer is not None:
            symbols = symbolizer.lookup(all_lookup_addresses(rec, elf))
        out.append((rec, symbols, warnings))
    return out


def _crash_reports(recs, elf: Optional[ElfFile], symbolizer: Optional[Symbolizer],
                   allow_mismatch: bool) -> List[str]:
    return [
        format_report(rec, symbols, elf, warnings)
        for rec, symbols, warnings in _crash_items(recs, elf, symbolizer, allow_mismatch)
    ]


def cmd_crash(args) -> int:
    data = read_file(args.input)
    recs, errors = load_crashes(data)
    for e in errors:
        _warn(e)
    if not recs:
        raise CliError(f"{args.input}: no crash records or crash dumps found"
                       + (f" ({len(errors)} invalid candidates)" if errors else ""))
    elf = ElfFile.from_path(args.elf) if args.elf else None
    symbolizer = None
    if elf is not None and not args.no_symbols:
        for rec in recs:  # architecture/build checks before running any tool
            check_elf(rec, elf, args.allow_mismatch)
        symbolizer = Symbolizer(args.elf, args.toolchain_prefix, args.symbolizer)
    items = _crash_items(recs, elf, symbolizer, args.allow_mismatch)
    if args.format == "json":
        doc = {
            "crashes": [crash_json(rec, symbols, elf, warnings) for rec, symbols, warnings in items],
            "errors": list(errors),
        }
        _write_out(args.output, json.dumps(doc, indent=1) + "\n")
    else:
        reports = [format_report(rec, symbols, elf, warnings) for rec, symbols, warnings in items]
        _write_out(args.output, "\n\n".join(reports) + "\n")
    return EXIT_PROBLEMS if args.strict and errors else EXIT_OK


# --- monitor -------------------------------------------------------------------------------------


def _monitor_crash_report(rec, elf, sym, allow_mismatch) -> str:
    try:
        return _crash_reports([rec], elf, sym, allow_mismatch)[0]
    except (CrashError, SymbolizerError, ElfError) as exc:
        return format_report(rec, None, None, [str(exc)])


def cmd_monitor(args) -> int:
    from .monitor import StreamMonitor, run_serial

    dictionary = _load_dict(args.dictionary)
    elf = ElfFile.from_path(args.elf) if args.elf else None
    if elf is not None and dictionary is None:
        try:
            dictionary = extract_from_elf(elf)
        except DictionaryError as exc:
            _warn(f"no dictionary from ELF: {exc}")
    symbolize = None
    if elf is not None:
        try:
            sym: Optional[Symbolizer] = Symbolizer(args.elf, args.toolchain_prefix, args.symbolizer)
        except SymbolizerError as exc:
            _warn(f"{exc}; crash dumps will not be symbolicated")
            sym = None
        symbolize = functools.partial(_monitor_crash_report, elf=elf, sym=sym,
                                      allow_mismatch=args.allow_mismatch)

    def out(line):
        print(line, flush=True)

    mon = StreamMonitor(out, dictionary, symbolize, host_timestamps=not args.no_host_time)
    try:
        run_serial(args.port, args.baud, mon)
    except KeyboardInterrupt:
        print("\nclio monitor: exiting", file=sys.stderr)
    except RuntimeError as exc:
        raise CliError(str(exc)) from exc
    return EXIT_OK


# --- trace / metrics / analyse ---------------------------------------------------------------


def cmd_trace(args) -> int:
    dictionary = _load_dict(args.dictionary)
    cap = _load_capture(args, dictionary)
    problems = cap.stats.corrupted + len(cap.gaps) + len(cap.session_errors)
    if args.format in ("chrome", "perfetto"):
        doc = to_chrome(cap, dictionary, domain=args.domain, include_logs=not args.no_logs)
        _write_out(args.output, json.dumps(doc) + "\n")
        od = doc["otherData"]
        problems += od["incomplete"] + od["orphan_ends"]
        print(f"{len(doc['traceEvents'])} trace events -> {args.output}; {od['time_base']}; "
              f"{od['incomplete']} incomplete, {od['skipped_records_without_timestamp']} records "
              "without timestamp skipped", file=sys.stderr)
    else:
        if not args.output or args.output == "-":
            raise CliError("CTF output needs a directory: -o <dir>")
        info = to_ctf(cap, dictionary, args.output, domain=args.domain)
        if info.get("skipped_overflow_time"):
            _warn(f"{info['skipped_overflow_time']} record(s) skipped: timestamp >= 2^64")
        problems += (
            info.get("incomplete", 0)
            + info.get("orphan_ends", 0)
            + info.get("skipped_negative_time", 0)
            + info.get("skipped_overflow_time", 0)
        )
        print(f"{info['events']} CTF events -> {args.output}/; {info['time_base']}; "
              f"{info['skipped_records_without_timestamp']} records without timestamp skipped",
              file=sys.stderr)
    return EXIT_PROBLEMS if args.strict and problems else EXIT_OK


def cmd_metrics(args) -> int:
    dictionary = _load_dict(args.dictionary)
    cap = _load_capture(args, dictionary)
    series, errors = summarise(cap, dictionary)
    if args.format == "text":
        text = metrics_text(series, errors)
    elif args.format == "json":
        text = json.dumps(to_json(series, errors), indent=1) + "\n"
    elif args.format == "csv":
        text = to_csv(series)
    else:
        doc = to_otlp(series, cap)
        ok, how = validate_otlp(doc)
        if not ok:
            raise CliError(f"generated OTLP document failed validation: {how}")
        print(f"OTLP/JSON {how}", file=sys.stderr)
        text = json.dumps(doc, indent=1) + "\n"
    for e in errors:
        _warn(e)
    _write_out(args.output, text)
    return EXIT_PROBLEMS if args.strict and errors else EXIT_OK


def cmd_analyse(args) -> int:
    dictionary = _load_dict(args.dictionary)
    cap = _load_capture(args, dictionary)
    rep = analyse(cap, dictionary)
    text = json.dumps(rep, indent=1) + "\n" if args.format == "json" else analyse_text(rep)
    _write_out(args.output, text)
    bad = (rep["stream"]["corrupted"] or rep["sequence"]["missing_records"]
           or not rep["loss_reconciles"])
    return EXIT_PROBLEMS if args.strict and bad else EXIT_OK


# --- flight / journal ----------------------------------------------------------------------------


def cmd_flight(args) -> int:
    dictionary = _load_dict(args.dictionary)
    img = parse_flight_image(read_file(args.image))
    if args.format == "json":
        text = json.dumps(flight_json(img, dictionary), indent=1) + "\n"
    else:
        text = flight_text(img, dictionary)
    _write_out(args.output, text)
    problems = int(img.header_repaired) + img.corrupt + img.uncommitted
    return EXIT_PROBLEMS if args.strict and problems else EXIT_OK


def cmd_journal(args) -> int:
    dictionary = _load_dict(args.dictionary)
    img = parse_journal_image(
        read_file(args.image),
        args.erase_size,
        program_size=args.program_size,
        journal_id=args.journal_id,
        erased_value=args.erased_value,
    )
    if args.export_capture:
        cap_bytes = export_capture_bytes(img)
        try:
            with open(args.export_capture, "wb") as f:
                f.write(cap_bytes)
        except OSError as exc:
            raise CliError(f"{args.export_capture}: cannot write: {exc.strerror}") from exc
    if args.format == "json":
        text = json.dumps(journal_json(img, dictionary), indent=1) + "\n"
    else:
        text = journal_text(img, dictionary)
    _write_out(args.output, text)
    corrupt_blocks = sum(1 for b in img.blocks if b.state == "corrupt")
    problems = len(img.torn_writes) + len(img.gaps) + corrupt_blocks
    return EXIT_PROBLEMS if args.strict and problems else EXIT_OK


# --- parser --------------------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="clio", description="Clio host tools")
    p.add_argument("--version", action="version", version=f"clio {__version__}")
    sub = p.add_subparsers(dest="command", required=True, metavar="command")

    def capture_args(sp, need_dict=True):
        sp.add_argument("capture", help="CLIOCAP1 capture or raw framed stream")
        sp.add_argument("--dictionary", "-d", required=need_dict, help="firmware.events.json")
        sp.add_argument("--allow-mismatch", action="store_true",
                        help="decode even if build ids differ")
        sp.add_argument("--reorder-window", type=int, default=64,
                        help="records held for reordering before a gap is declared (default 64)")
        sp.add_argument("-o", "--output", help="output file (default stdout)")
        sp.add_argument("--strict", action="store_true",
                        help=f"exit {EXIT_PROBLEMS} if the input had problems")

    sp = sub.add_parser("dict", help="extract the event dictionary from an ELF")
    sp.add_argument("elf")
    sp.add_argument("-o", "--output", help="output JSON (default <elf>.events.json)")
    sp.add_argument("--no-verify", action="store_true", help="skip FNV-1a id verification")
    sp.set_defaults(func=cmd_dict)

    sp = sub.add_parser("decode", help="decode a capture to text or JSON")
    capture_args(sp, need_dict=False)
    sp.add_argument("--elf", help="firmware ELF (build-id check, or dictionary source)")
    sp.add_argument("--format", choices=["text", "json"], default="text")
    sp.set_defaults(func=cmd_decode)

    sp = sub.add_parser("crash", help="decode crash records or text crash dumps")
    sp.add_argument("input", help="crash record file, capture, or text log with crash dumps")
    sp.add_argument("--elf", help="firmware ELF for symbolication")
    sp.add_argument("--toolchain-prefix", default="arm-none-eabi-")
    sp.add_argument("--symbolizer", choices=["auto", "addr2line", "llvm-symbolizer"],
                    default="auto")
    sp.add_argument("--no-symbols", action="store_true")
    sp.add_argument("--allow-mismatch", action="store_true")
    sp.add_argument("--format", choices=["text", "json"], default="text")
    sp.add_argument("-o", "--output")
    sp.add_argument("--strict", action="store_true")
    sp.set_defaults(func=cmd_crash)

    sp = sub.add_parser("monitor", help="serial monitor with live decoding")
    sp.add_argument("--port", "-p", required=True)
    sp.add_argument("--baud", "-b", type=int, default=115200)
    sp.add_argument("--elf", "-e")
    sp.add_argument("--dictionary", "-d")
    sp.add_argument("--toolchain-prefix", default="arm-none-eabi-")
    sp.add_argument("--symbolizer", choices=["auto", "addr2line", "llvm-symbolizer"],
                    default="auto")
    sp.add_argument("--allow-mismatch", action="store_true")
    sp.add_argument("--no-host-time", action="store_true",
                    help="do not prefix lines with host receive time")
    sp.set_defaults(func=cmd_monitor)

    sp = sub.add_parser("trace", help="export trace records")
    capture_args(sp)
    sp.add_argument("--format", choices=["chrome", "perfetto", "ctf"], default="chrome",
                    help="chrome/perfetto: Chrome Trace Event JSON; ctf: CTF 1.8 directory")
    sp.add_argument("--domain", type=int, help="clock domain to export (default: first used)")
    sp.add_argument("--no-logs", action="store_true", help="do not export log records as instants")
    sp.set_defaults(func=cmd_trace)

    sp = sub.add_parser("metrics", help="summarise metric records")
    capture_args(sp)
    sp.add_argument("--format", choices=["text", "json", "csv", "otlp-json"], default="text")
    sp.set_defaults(func=cmd_metrics)

    sp = sub.add_parser("analyse", aliases=["analyze"], help="capture health report")
    capture_args(sp, need_dict=False)
    sp.add_argument("--format", choices=["text", "json"], default="text")
    sp.set_defaults(func=cmd_analyse)

    sp = sub.add_parser("flight", help="inspect a raw flight-recorder retained-RAM image")
    sp.add_argument("image", help="raw flight-recorder binary image")
    sp.add_argument("--dictionary", "--dict", "-d", dest="dictionary", help="firmware.events.json")
    sp.add_argument("--format", choices=["text", "json"], default="text")
    sp.add_argument("-o", "--output", help="output file (default stdout)")
    sp.add_argument("--strict", action="store_true",
                    help=f"exit {EXIT_PROBLEMS} if the image had anomalies")
    sp.set_defaults(func=cmd_flight)

    sp = sub.add_parser("journal", help="inspect a raw flash journal image")
    sp.add_argument("image", help="raw flash journal binary image")
    sp.add_argument("--erase-size", type=int, required=True, help="erase block size in bytes")
    sp.add_argument("--program-size", type=int, help="program granularity in bytes (auto if omitted)")
    sp.add_argument("--journal-id", type=lambda s: int(s, 0),
                    help="expected journal id (auto-detected if omitted)")
    sp.add_argument("--erased-value", type=lambda s: int(s, 0), default=0xFF,
                    help="erased byte value (default 0xFF)")
    sp.add_argument("--dictionary", "--dict", "-d", dest="dictionary", help="firmware.events.json")
    sp.add_argument("--format", choices=["text", "json"], default="text")
    sp.add_argument("--export-capture", metavar="FILE",
                    help="export committed records as a CLIOCAP1 capture file")
    sp.add_argument("-o", "--output", help="output file (default stdout)")
    sp.add_argument("--strict", action="store_true",
                    help=f"exit {EXIT_PROBLEMS} if torn writes, gaps, or corrupt blocks exist")
    sp.set_defaults(func=cmd_journal)
    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (
        CliError,
        CaptureError,
        DictionaryError,
        ElfError,
        CrashError,
        SymbolizerError,
        ExportError,
        FlightError,
        JournalError,
    ) as exc:
        print(f"clio {args.command}: error: {exc}", file=sys.stderr)
        return EXIT_ERROR
    except BrokenPipeError:
        return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
