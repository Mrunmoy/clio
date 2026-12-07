// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Compiled with -O2 -D_FORTIFY_SOURCE=2: glibc's <syslog.h> then turns these calls into
// __syslog_chk / __vsyslog_chk, which the interposing library must also catch.

#include <cstdarg>
#include <syslog.h>

extern "C" void fortified_syslog(int pri, const char* text)
{
    syslog(pri, "fortified %s", text);
}

static void fortified_v(int pri, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsyslog(pri, fmt, ap);
    va_end(ap);
}

extern "C" void fortified_vsyslog(int pri, const char* text)
{
    fortified_v(pri, "fortified v %s", text);
}

extern "C" int fortify_level()
{
#ifdef __USE_FORTIFY_LEVEL
    return __USE_FORTIFY_LEVEL;
#else
    return 0;
#endif
}
