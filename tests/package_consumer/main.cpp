// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

#include "clio/buffer/ring.hpp"
#include "clio/log.hpp"
#include "clio/log/logger.hpp"

#include <cstdio>

int main()
{
    alignas(8) static unsigned char mem[1024];
    static clio::buffer::mpsc_ring ring;
    if (ring.init(mem, sizeof mem) != clio::status::ok)
    {
        return 1;
    }
    static clio::log::logger log;
    (void)log.init(ring);
    clio::log::install(&log);
    CLIO_INFO("installed package works: {}", 42);
    const auto v = ring.peek();
    std::printf("record bytes=%u\n", v.size);
    return CLIO_LOG_ENABLED(default, 2) && v.size == 0 ? 1 : 0;
}
