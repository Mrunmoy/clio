/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com> */

/* POSIX <syslog.h> API on top of Clio (docs/COMPATIBILITY.md).
 *
 * clio_openlog / clio_syslog / clio_vsyslog / clio_setlogmask / clio_closelog are always
 * available. The standard names (openlog, syslog, vsyslog, setlogmask, closelog) are defined by
 * clio_compat_posix_syslog only when the C library has no <syslog.h> (newlib, picolibc), and by
 * the clio_compat_posix_syslog_interpose target, which an application on a hosted libc (glibc)
 * links explicitly to route its syslog() calls into Clio. The interposing target also defines
 * glibc's _FORTIFY_SOURCE entry points __syslog_chk / __vsyslog_chk.
 *
 * Constants: when <syslog.h> is not included first, the POSIX constants below are defined with
 * the values glibc, musl and the BSDs use (RFC 5424 section 6.2.1 numbering). */

#ifndef CLIO_COMPAT_POSIX_SYSLOG_H
#define CLIO_COMPAT_POSIX_SYSLOG_H

#include <stdarg.h>

#ifndef LOG_EMERG
#define LOG_EMERG 0
#define LOG_ALERT 1
#define LOG_CRIT 2
#define LOG_ERR 3
#define LOG_WARNING 4
#define LOG_NOTICE 5
#define LOG_INFO 6
#define LOG_DEBUG 7

#define LOG_KERN (0 << 3)
#define LOG_USER (1 << 3)
#define LOG_MAIL (2 << 3)
#define LOG_DAEMON (3 << 3)
#define LOG_AUTH (4 << 3)
#define LOG_SYSLOG (5 << 3)
#define LOG_LPR (6 << 3)
#define LOG_NEWS (7 << 3)
#define LOG_UUCP (8 << 3)
#define LOG_CRON (9 << 3)
#define LOG_AUTHPRIV (10 << 3)
#define LOG_FTP (11 << 3)
#define LOG_LOCAL0 (16 << 3)
#define LOG_LOCAL1 (17 << 3)
#define LOG_LOCAL2 (18 << 3)
#define LOG_LOCAL3 (19 << 3)
#define LOG_LOCAL4 (20 << 3)
#define LOG_LOCAL5 (21 << 3)
#define LOG_LOCAL6 (22 << 3)
#define LOG_LOCAL7 (23 << 3)

#define LOG_PRIMASK 0x07
#define LOG_FACMASK 0x03f8
#define LOG_PRI(p) ((p) & LOG_PRIMASK)
#define LOG_FAC(p) (((p) & LOG_FACMASK) >> 3)
#define LOG_MAKEPRI(fac, pri) ((fac) | (pri))
#define LOG_MASK(pri) (1 << (pri))
#define LOG_UPTO(pri) ((1 << ((pri) + 1)) - 1)

#define LOG_PID 0x01
#define LOG_CONS 0x02
#define LOG_ODELAY 0x04
#define LOG_NDELAY 0x08
#define LOG_NOWAIT 0x10
#define LOG_PERROR 0x20
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    void clio_openlog(const char* ident, int option, int facility);
    void clio_syslog(int priority, const char* format, ...) __attribute__((format(printf, 2, 3)));
    void clio_vsyslog(int priority, const char* format, va_list ap)
        __attribute__((format(printf, 2, 0)));
    int clio_setlogmask(int mask);
    void clio_closelog(void);

#ifdef __cplusplus
}
#endif

/* Standard names for C libraries without <syslog.h> (newlib, picolibc). With syslog
 * compatibility compiled out they expand to nothing and their arguments are not evaluated. */
#if defined(__has_include)
#if __has_include(<clio_generated_config.h>)
#include <clio_generated_config.h>
#endif
#if !__has_include(<syslog.h>)
#define CLIO_COMPAT_DECLARE_SYSLOG_NAMES 1
#endif
#endif

#if defined(CLIO_COMPAT_DECLARE_SYSLOG_NAMES) && !defined(CLIO_COMPAT_IMPLEMENTATION)
#if (defined(CLIO_ENABLE) && !CLIO_ENABLE) ||                                                      \
    (defined(CLIO_ENABLE_SYSLOG_COMPAT) && !CLIO_ENABLE_SYSLOG_COMPAT)
static inline int clio_compat_setlogmask_disabled(void)
{
    return 0xFF;
}
#define openlog(ident, option, facility) ((void)0)
#define syslog(...) ((void)0)
#define vsyslog(priority, format, ap) ((void)0)
#define setlogmask(mask) clio_compat_setlogmask_disabled()
#define closelog() ((void)0)
#else
#ifdef __cplusplus
extern "C"
{
#endif
    void openlog(const char* ident, int option, int facility);
    void syslog(int priority, const char* format, ...) __attribute__((format(printf, 2, 3)));
    void vsyslog(int priority, const char* format, va_list ap)
        __attribute__((format(printf, 2, 0)));
    int setlogmask(int mask);
    void closelog(void);
#ifdef __cplusplus
}
#endif
#endif
#endif

#endif
