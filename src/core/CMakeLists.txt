# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_core ALIAS clio::core
    SOURCES core.cpp wire.cpp
    PUBLIC_DEPS clio::config)

clio_add_test(clio_core_tests SOURCES tests/test_wire.cpp tests/test_core.cpp LIBS clio::core)
