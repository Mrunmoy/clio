# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

# Module configuration used by Clio's own test binaries.
if(PROJECT_IS_TOP_LEVEL)
    clio_register_module(NAME storage LEVEL DEBUG)
    clio_register_module(NAME network LEVEL ERROR TRACE OFF)
endif()
