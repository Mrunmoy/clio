// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Compile-time feature configuration.
//
// All switches are plain macros so that disabled instrumentation can be removed by the
// preprocessor. A build normally provides one generated header (clio_generated_config.h) through
// the clio::config target so every translation unit sees identical values. Without it, the
// defaults below apply. See docs/CONFIGURATION.md.

#pragma once

#if defined(__has_include)
#if __has_include(<clio_generated_config.h>)
#include <clio_generated_config.h>
#endif
#endif

#define CLIO_LEVEL_TRACE 0
#define CLIO_LEVEL_DEBUG 1
#define CLIO_LEVEL_INFO 2
#define CLIO_LEVEL_NOTICE 3
#define CLIO_LEVEL_WARNING 4
#define CLIO_LEVEL_ERROR 5
#define CLIO_LEVEL_CRITICAL 6
#define CLIO_LEVEL_ALERT 7
#define CLIO_LEVEL_EMERGENCY 8
#define CLIO_LEVEL_OFF 9

#ifndef CLIO_ENABLE
#define CLIO_ENABLE 1
#endif

#if CLIO_ENABLE
#define CLIO_DETAIL_FEATURE_DEFAULT 1
#else
#define CLIO_DETAIL_FEATURE_DEFAULT 0
#endif

#ifndef CLIO_ENABLE_LOGGING
#define CLIO_ENABLE_LOGGING CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_BINARY_LOGGING
#define CLIO_ENABLE_BINARY_LOGGING CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_TRACING
#define CLIO_ENABLE_TRACING CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_METRICS
#define CLIO_ENABLE_METRICS CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_PROFILING
#define CLIO_ENABLE_PROFILING CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_FLIGHT_RECORDER
#define CLIO_ENABLE_FLIGHT_RECORDER CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_CRASH_CAPTURE
#define CLIO_ENABLE_CRASH_CAPTURE CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_PERSISTENCE
#define CLIO_ENABLE_PERSISTENCE CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_RUNTIME_FILTERING
#define CLIO_ENABLE_RUNTIME_FILTERING CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_STDIO_COMPAT
#define CLIO_ENABLE_STDIO_COMPAT CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_SYSLOG_COMPAT
#define CLIO_ENABLE_SYSLOG_COMPAT CLIO_DETAIL_FEATURE_DEFAULT
#endif
#ifndef CLIO_ENABLE_DISTRIBUTED_TRACING
#define CLIO_ENABLE_DISTRIBUTED_TRACING CLIO_DETAIL_FEATURE_DEFAULT
#endif

// Instrumentation detail switches.
#ifndef CLIO_ENABLE_SOURCE_LOCATION
#define CLIO_ENABLE_SOURCE_LOCATION 1
#endif
#ifndef CLIO_ENABLE_FLOAT_ARGS
#define CLIO_ENABLE_FLOAT_ARGS 1
#endif
// 1 (default): disabled call sites keep their arguments inside an unevaluated sizeof operand, so
// they still type-check and count as used, but generate no code, evaluate nothing and emit no
// strings. 0: disabled call sites expand to ((void)0) and arguments are not even parsed (variables
// used only for logging then trigger unused-variable warnings).
#ifndef CLIO_DISABLED_TYPECHECK
#define CLIO_DISABLED_TYPECHECK 1
#endif
// 0 (default): 32-bit statistics counters (safe on 32-bit/constrained targets like Cortex-M0).
// 1: 64-bit statistics counters for long-duration runs without periodic snapshot-and-reset.
#ifndef CLIO_STATS_64BIT
#define CLIO_STATS_64BIT 0
#endif

#ifndef CLIO_DEFAULT_LOG_LEVEL
#define CLIO_DEFAULT_LOG_LEVEL CLIO_LEVEL_INFO
#endif

// Default enablement of tracing / profiling / metrics for modules that are not registered.
#ifndef CLIO_DEFAULT_TRACE
#define CLIO_DEFAULT_TRACE 1
#endif
#ifndef CLIO_DEFAULT_PROFILE
#define CLIO_DEFAULT_PROFILE 1
#endif
#ifndef CLIO_DEFAULT_METRICS
#define CLIO_DEFAULT_METRICS 1
#endif

// Resource budgets (bytes / counts). Static assertions in the modules enforce them.
#ifndef CLIO_MAX_EVENT_SIZE
#define CLIO_MAX_EVENT_SIZE 256
#endif
#ifndef CLIO_MAX_STRING_ARG
#define CLIO_MAX_STRING_ARG 64
#endif
#ifndef CLIO_MAX_MODULES
#define CLIO_MAX_MODULES 32
#endif
#ifndef CLIO_MAX_SINKS
#define CLIO_MAX_SINKS 4
#endif
#ifndef CLIO_MAX_METRICS
#define CLIO_MAX_METRICS 64
#endif
#ifndef CLIO_MAX_TRACE_CONTEXTS
#define CLIO_MAX_TRACE_CONTEXTS 16
#endif

// Per-level default enablement for modules without a registration, derived from
// CLIO_DEFAULT_LOG_LEVEL. CLIO_DEFAULT_LOG_<n> is defined as 1 when level n is compiled in.
#if CLIO_DEFAULT_LOG_LEVEL <= 0
#define CLIO_DEFAULT_LOG_0 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 1
#define CLIO_DEFAULT_LOG_1 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 2
#define CLIO_DEFAULT_LOG_2 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 3
#define CLIO_DEFAULT_LOG_3 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 4
#define CLIO_DEFAULT_LOG_4 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 5
#define CLIO_DEFAULT_LOG_5 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 6
#define CLIO_DEFAULT_LOG_6 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 7
#define CLIO_DEFAULT_LOG_7 1
#endif
#if CLIO_DEFAULT_LOG_LEVEL <= 8
#define CLIO_DEFAULT_LOG_8 1
#endif

// Name of the dictionary section holding event descriptors. The embedded linker snippet
// (cmake/clio_dict.ld) marks it INFO so descriptors occupy no target memory.
#define CLIO_DICT_SECTION "clio_dict"
