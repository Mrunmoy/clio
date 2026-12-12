# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
"""Verify Python package version stays synchronized with CMakeLists.txt."""

import pathlib
import re

import clio_tools


def test_python_version_matches_cmake_project_version() -> None:
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    cmake_text = (repo_root / "CMakeLists.txt").read_text(encoding="utf-8")
    match = re.search(r"^\s*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\s*$", cmake_text, re.MULTILINE)
    assert match is not None, "Could not find project(clio VERSION X.Y.Z) in CMakeLists.txt"
    assert clio_tools.__version__ == match.group(1)
