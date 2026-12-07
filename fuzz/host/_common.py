# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Shared setup for the atheris harnesses: puts host/ on sys.path."""

import os
import sys

HOST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "host")
sys.path.insert(0, os.path.normpath(HOST))
