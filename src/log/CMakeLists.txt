# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_log ALIAS clio::log
    SOURCES logger.cpp
    PUBLIC_DEPS clio::buffer clio::core)

clio_add_test(clio_log_tests SOURCES tests/test_logger.cpp tests/test_macros.cpp LIBS clio::log)
