// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/sinks/basic_sinks.hpp"

namespace clio::sinks
{

status memory_sink::consume(const wire::parsed_record& rec, bytes_view raw) noexcept
{
    std::uint8_t buf[k_max_frame];
    const std::size_t n = wire::frame_record({raw.data, rec.record_size}, buf, sizeof buf);
    if (n == 0)
    {
        return status::invalid_argument;
    }
    return m_queue.push(buf, n) ? status::ok : status::no_space;
}

} // namespace clio::sinks
