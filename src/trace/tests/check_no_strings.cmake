# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>
#
# Fails if any object in OFF_OBJECTS contains MARKER, or if no object in ON_OBJECTS does.

foreach(obj IN LISTS OFF_OBJECTS)
    file(STRINGS "${obj}" hits REGEX "${MARKER}")
    if(hits)
        message(FATAL_ERROR "compiled-out object ${obj} contains '${MARKER}': ${hits}")
    endif()
endforeach()
set(found FALSE)
foreach(obj IN LISTS ON_OBJECTS)
    file(STRINGS "${obj}" hits REGEX "${MARKER}")
    if(hits)
        set(found TRUE)
    endif()
endforeach()
if(NOT found)
    message(FATAL_ERROR "control object does not contain '${MARKER}'; the scan is not valid")
endif()
message(STATUS "elimination check passed")
