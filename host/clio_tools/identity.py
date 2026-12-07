# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Module and event identities (docs/EVENT_FORMAT.md, "Identities")."""

from __future__ import annotations

FNV_OFFSET = 0x811C9DC5
FNV_PRIME = 0x01000193


def fnv1a32(data: bytes) -> int:
    h = FNV_OFFSET
    for byte in data:
        h ^= byte
        h = (h * FNV_PRIME) & 0xFFFFFFFF
    return h


def _b(s) -> bytes:
    return s.encode("utf-8") if isinstance(s, str) else bytes(s)


def module_id(name) -> int:
    h = fnv1a32(_b(name))
    mid = (h >> 16) ^ (h & 0xFFFF)
    return mid or 1


def event_id(kind: int, level: int, module, text, signature) -> int:
    data = bytes([kind & 0xFF, level & 0xFF]) + _b(module) + b"\x00" + _b(text) + b"\x00"
    return fnv1a32(data + _b(signature))
