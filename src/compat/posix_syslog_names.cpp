// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#define CLIO_COMPAT_IMPLEMENTATION 1

// Standard POSIX names for the Clio syslog bridge. Compiled into clio_compat_posix_syslog only
// when the C library has no <syslog.h>; the interposing target defines
// CLIO_COMPAT_INTERPOSE_SYSLOG to provide them on a hosted libc as well. <syslog.h> is never
// included here, so the definitions cannot clash with the libc declarations.

#include "clio/compat/posix_syslog.h"

#include <cstdio> // defines __GLIBC__ on glibc

#if defined(CLIO_COMPAT_INTERPOSE_SYSLOG) || !__has_include(<syslog.h>)

extern "C"
{

    void openlog(const char* ident, int option, int facility)
    {
        clio_openlog(ident, option, facility);
    }

    void closelog(void)
    {
        clio_closelog();
    }

    int setlogmask(int mask)
    {
        return clio_setlogmask(mask);
    }

    void vsyslog(int priority, const char* format, va_list ap)
    {
        clio_vsyslog(priority, format, ap);
    }

    void syslog(int priority, const char* format, ...)
    {
        va_list ap;
        va_start(ap, format);
        clio_vsyslog(priority, format, ap);
        va_end(ap);
    }

#if defined(CLIO_COMPAT_INTERPOSE_SYSLOG) && defined(__GLIBC__)
    // glibc's _FORTIFY_SOURCE wrappers turn syslog()/vsyslog() calls into these.
    void __syslog_chk(int priority, int, const char* format, ...)
    {
        va_list ap;
        va_start(ap, format);
        clio_vsyslog(priority, format, ap);
        va_end(ap);
    }

    void __vsyslog_chk(int priority, int, const char* format, va_list ap)
    {
        clio_vsyslog(priority, format, ap);
    }
#endif
}

#endif
