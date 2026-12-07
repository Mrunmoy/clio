// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Metric record export through a logger (target clio::metrics_export, depends on clio::log).
//
// Snapshots become Metric records (docs/EVENT_FORMAT.md, kind 5) published with
// clio::log::logger::emit_raw. Values are cumulative (OpenTelemetry cumulative temporality);
// use clio::metrics::delta() for delta temporality. A record that does not fit
// CLIO_MAX_EVENT_SIZE is rejected (status::no_space), never truncated: a truncated histogram
// would misreport its distribution.
//
// Context: export functions read the registry with snapshot() and are safe in task context;
// they are not intended for ISRs (they encode up to CLIO_MAX_EVENT_SIZE bytes on the stack).

#pragma once

#include "clio/log/logger.hpp"
#include "clio/metrics/registry.hpp"

#include <cstddef>
#include <cstdint>

namespace clio::metrics
{

// Encodes the record arguments (tagged argument area) of a snapshot.
status encode_payload(const metric_snapshot& s, std::uint8_t* out, std::size_t cap,
                      std::size_t& len, std::uint8_t& argc) noexcept;

status export_metric(log::logger& l, const metric_snapshot& s) noexcept;

struct export_result
{
    std::uint32_t exported = 0;
    std::uint32_t failed = 0;
};

export_result export_all(log::logger& l, const registry& r) noexcept;

// Exports the whole registry once per interval. poll() is cheap when not due.
class periodic_exporter
{
public:
    status init(const registry& r, log::logger& l, std::uint64_t interval_ticks) noexcept;
    // Exports if `now` is at least one interval after the previous export (the first poll
    // exports). Returns disabled when not due.
    status poll(std::uint64_t now, export_result* result = nullptr) noexcept;

private:
    const registry* m_registry = nullptr;
    log::logger* m_logger = nullptr;
    std::uint64_t m_interval = 0;
    std::uint64_t m_last = 0;
    bool m_started = false;
};

} // namespace clio::metrics
