# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_journal ALIAS clio::journal
    SOURCES journal.cpp
    PUBLIC_DEPS clio::core)

clio_add_test(clio_journal_tests
    SOURCES tests/test_journal.cpp tests/test_power_cut.cpp
    LIBS clio::journal)
