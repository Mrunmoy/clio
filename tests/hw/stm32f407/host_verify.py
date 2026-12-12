#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Host verifier for physical STM32F407 (FK407) Clio qualification and endurance runs.

Reads exclusively from the CMSIS-DAP probe 0552 UART, logs structured telemetry lines,
captures raw binary Clio stream_sink (COBS + CRC-32 + 0x00) batches delimited by
CLIO_BIN_BEGIN / CLIO_BIN_END, and decodes them with Clio's independent host wire decoder
(host/clio_tools/wire.py).
"""

from __future__ import annotations

import argparse
import datetime
import pathlib
import sys
import time
from typing import Optional

import serial

CLIO_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(CLIO_ROOT / "host"))

from clio_tools import wire  # noqa: E402

DEFAULT_PORT = (
    "/dev/serial/by-id/"
    "usb-Raspberry_Pi_Debugprobe_Zero__CMSIS-DAP__0552-if01"
)
BIN_BEGIN = b"CLIO_BIN_BEGIN\n"
BIN_END = b"\nCLIO_BIN_END\n"


def utc_now() -> str:
    return datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def main() -> int:
    ap = argparse.ArgumentParser(description="Verify Clio physical STM32F407 UART output")
    ap.add_argument("--port", default=DEFAULT_PORT, help="Serial device for probe 0552")
    ap.add_argument("--baud", type=int, default=115200, help="UART baud rate")
    ap.add_argument("--timeout", type=float, default=60.0, help="Overall timeout in seconds")
    ap.add_argument(
        "--min-bin-records",
        type=int,
        default=16,
        help="Minimum decoded binary Clio wire records required",
    )
    ap.add_argument("--log", type=pathlib.Path, default=None, help="Optional log file path")
    ap.add_argument(
        "--bin-dump",
        type=pathlib.Path,
        default=None,
        help="Optional file to save raw MCU binary stream bytes",
    )
    args = ap.parse_args()

    if "0552" not in args.port and args.port != "/dev/ttyACM4":
        print(
            f"ERROR: Refusing to open non-0552 serial port '{args.port}'",
            file=sys.stderr,
        )
        return 2

    log_fh = args.log.open("w", encoding="utf-8", buffering=1) if args.log else None
    bin_fh = args.bin_dump.open("wb") if args.bin_dump else None

    def emit(msg: str) -> None:
        line = f"[{utc_now()}] {msg}"
        print(line, flush=True)
        if log_fh is not None:
            log_fh.write(line + "\n")

    buf = bytearray()
    in_bin = False
    bin_batches = 0
    total_bin_bytes = 0
    total_bin_records = 0
    total_wire_errors = 0
    result_pass: Optional[bool] = None

    deadline = time.monotonic() + args.timeout

    try:
        with serial.Serial(args.port, args.baud, timeout=0.1) as ser:
            # Drain any stale bytes queued inside the probe's USB CDC FIFO from a prior boot.
            drain_until = time.monotonic() + 0.15
            while time.monotonic() < drain_until:
                if not ser.read(4096):
                    break
            ser.reset_input_buffer()
            ser.timeout = 0.25
            emit(f"HOST_LISTEN port={args.port} baud={args.baud} timeout_s={args.timeout}")

            while time.monotonic() < deadline:
                chunk = ser.read(4096)
                if chunk:
                    buf.extend(chunk)

                while True:
                    if not in_bin:
                        # Look for either BIN_BEGIN or a complete text line.
                        nl = buf.find(b"\n")
                        if nl == -1:
                            break
                        line_bytes = bytes(buf[: nl + 1])
                        del buf[: nl + 1]
                        if line_bytes.endswith(BIN_BEGIN):
                            in_bin = True
                            continue
                        text = line_bytes.decode("utf-8", errors="replace").rstrip("\r\n")
                        if not text:
                            continue
                        emit(f"MCU: {text}")
                        if text.startswith("CLIO_HW_RESULT PASS"):
                            result_pass = True
                        elif text.startswith("CLIO_HW_RESULT FAIL"):
                            result_pass = False
                    else:
                        end_idx = buf.find(BIN_END)
                        if end_idx == -1:
                            # If the MCU was reset mid-binary-batch, resync on the newer BIN_BEGIN.
                            re_begin = buf.find(BIN_BEGIN)
                            if re_begin != -1:
                                del buf[: re_begin + len(BIN_BEGIN)]
                            break
                        raw = bytes(buf[:end_idx])
                        del buf[: end_idx + len(BIN_END)]
                        in_bin = False
                        # If a reset happened inside this capture window, take only bytes after the last BIN_BEGIN.
                        last_begin = raw.rfind(BIN_BEGIN)
                        if last_begin != -1:
                            raw = raw[last_begin + len(BIN_BEGIN) :]
                        bin_batches += 1
                        total_bin_bytes += len(raw)
                        if bin_fh is not None:
                            bin_fh.write(raw)
                            bin_fh.flush()

                        items, stats, _ = wire.iter_stream(raw)
                        recs = [
                            it.record
                            for it in items
                            if getattr(it, "record", None) is not None
                        ]
                        batch_recs = len(recs)
                        batch_errs = (
                            stats.crc_errors
                            + stats.cobs_errors
                            + stats.malformed
                            + stats.corrupted
                        )
                        total_bin_records += batch_recs
                        total_wire_errors += batch_errs

                        sample_info = ""
                        if batch_recs > 0:
                            first = recs[0]
                            last = recs[-1]
                            sample_info = (
                                f" first_seq={first.sequence} last_seq={last.sequence}"
                                f" first_kind={wire.KIND_NAMES.get(first.kind, first.kind)}"
                            )

                        emit(
                            f"HOST_DECODE batch={bin_batches} bytes={len(raw)}"
                            f" records={batch_recs} frames={stats.frames}"
                            f" crc_err={stats.crc_errors} cobs_err={stats.cobs_errors}"
                            f" malformed={stats.malformed} corrupted={stats.corrupted}{sample_info}"
                        )

                if result_pass is not None:
                    break
    finally:
        if log_fh is not None:
            log_fh.close()
        if bin_fh is not None:
            bin_fh.close()

    ok = (
        result_pass is True
        and total_wire_errors == 0
        and total_bin_records >= args.min_bin_records
    )
    summary = (
        f"HOST_SUMMARY result={'PASS' if ok else 'FAIL'}"
        f" mcu_pass={result_pass}"
        f" bin_batches={bin_batches}"
        f" bin_bytes={total_bin_bytes}"
        f" decoded_records={total_bin_records}"
        f" wire_errors={total_wire_errors}"
    )
    print(f"[{utc_now()}] {summary}", flush=True)
    if args.log is not None:
        with args.log.open("a", encoding="utf-8") as fh:
            fh.write(f"[{utc_now()}] {summary}\n")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
