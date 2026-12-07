# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

clio_add_module(clio_buffer ALIAS clio::buffer INTERFACE PUBLIC_DEPS clio::core)

clio_add_test(clio_buffer_tests SOURCES tests/test_ring.cpp LIBS clio::buffer)
