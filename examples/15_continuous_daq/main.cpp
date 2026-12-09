// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Example 15: Continuous DAQ diagnostics combining binary logging, bounded metrics, scoped
// instrumentation profiling, flight recorder triggering, and persistent flash journaling.

#include "clio/buffer/ring.hpp"
#include "clio/flight_recorder/recorder.hpp"
#include "clio/journal/journal.hpp"
#include "clio/log.hpp"
#include "clio/metrics/export.hpp"
#include "clio/metrics/registry.hpp"
#include "clio/profile.hpp"
#include "clio/profile/export.hpp"
#include "clio/profile/host_clock.hpp"
#include "clio/sinks/basic_sinks.hpp"
#include "clio/sinks/dispatcher.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace
{

alignas(8) std::uint8_t g_ring_mem[8192];
alignas(8) std::uint8_t g_fr_mem[clio::flight_recorder::region_size(2048U)];
clio::metrics::metric_slot g_metric_slots[6];
clio::metrics::histogram_storage<3> g_dma_hist_buckets;
clio::profile::scope_entry g_prof_table[6];
clio::profile::frame g_prof_stack[6];
std::uint8_t g_journal_scratch[128];
std::uint8_t g_journal_payload[512];

class daq_flash final : public clio::journal::storage
{
public:
    static constexpr std::uint32_t k_block_size = 512U;
    static constexpr std::uint32_t k_blocks = 4U;
    static constexpr std::uint32_t k_total = k_block_size * k_blocks;

    daq_flash() noexcept
    {
        std::memset(m_mem, 0xFF, sizeof m_mem);
    }

    [[nodiscard]] clio::journal::geometry geom() const noexcept override
    {
        return {k_total, 1U, 4U, k_block_size, 0xFFU, true, true};
    }

    clio::status read(std::uint32_t addr, void* dst, std::size_t n) noexcept override
    {
        if (addr > k_total || n > (k_total - addr))
        {
            return clio::status::invalid_argument;
        }
        std::memcpy(dst, m_mem + addr, n);
        return clio::status::ok;
    }

    clio::status program(std::uint32_t addr, const void* src, std::size_t n) noexcept override
    {
        if (addr > k_total || n > (k_total - addr))
        {
            return clio::status::invalid_argument;
        }
        const auto* p = static_cast<const std::uint8_t*>(src);
        for (std::size_t i = 0; i < n; ++i)
        {
            m_mem[addr + i] &= p[i];
        }
        return clio::status::ok;
    }

    clio::status erase(std::uint32_t block_addr) noexcept override
    {
        if (block_addr >= k_total || (block_addr % k_block_size) != 0U)
        {
            return clio::status::invalid_argument;
        }
        std::memset(m_mem + block_addr, 0xFF, k_block_size);
        return clio::status::ok;
    }

private:
    std::uint8_t m_mem[k_total]{};
};

struct daq_pipeline_sink_ctx
{
    clio::flight_recorder::recorder* fr = nullptr;
    clio::journal::journal* journal = nullptr;
    std::uint32_t total_records = 0;
    std::uint32_t journaled_alerts = 0;
};

clio::status daq_record_router(void* ctx, const clio::wire::parsed_record& rec,
                               clio::bytes_view raw) noexcept
{
    auto* c = static_cast<daq_pipeline_sink_ctx*>(ctx);
    ++c->total_records;
    if (!c->fr->frozen())
    {
        const clio::status fr_st = c->fr->append(raw, static_cast<clio::level>(rec.h.lvl));
        if (!clio::ok(fr_st) && fr_st != clio::status::disabled)
        {
            return fr_st;
        }
    }
    if (rec.h.lvl >= CLIO_LEVEL_ERROR)
    {
        const clio::status j_st = c->journal->append(raw);
        if (!clio::ok(j_st))
        {
            return j_st;
        }
        ++c->journaled_alerts;
    }
    return clio::status::ok;
}

volatile std::uint32_t g_dsp_acc = 0;

void acquire_batch(std::uint32_t batch_id) noexcept
{
    CLIO_PROFILE_SCOPE("acquire_batch");
    std::uint32_t sum = 0;
    for (std::uint32_t i = 0; i < 500U; ++i)
    {
        sum += (batch_id + i) ^ 0x33U;
    }
    g_dsp_acc = sum;
}

void process_fft(std::uint32_t batch_id) noexcept
{
    CLIO_PROFILE_SCOPE("process_fft");
    std::uint32_t sum = 0;
    for (std::uint32_t i = 0; i < 800U; ++i)
    {
        sum += (batch_id * 7U + i);
    }
    g_dsp_acc = sum;
}

bool count_journal_cb(void* ctx, const clio::journal::record_info&, clio::bytes_view) noexcept
{
    ++(*static_cast<std::uint32_t*>(ctx));
    return true;
}

} // namespace

int main()
{
    const clio::clock_source clock = clio::profile::host::steady_clock_source(0U);

    // 1. Ring + Logger + Dispatcher
    clio::buffer::mpsc_ring ring;
    if (!clio::ok(ring.init(g_ring_mem, sizeof g_ring_mem, 512U)))
    {
        return 1;
    }
    clio::log::logger logger;
    if (!clio::ok(logger.init(ring, &clock)))
    {
        return 1;
    }
    logger.set_priority_level(clio::level::error);
    clio::log::install(&logger);

    // 2. Flight Recorder (triggers on ERROR, captures 2 post-trigger records then freezes)
    clio::flight_recorder::recorder fr;
    clio::flight_recorder::config fr_cfg{};
    fr_cfg.boot_id = 1U;
    fr_cfg.clock = clock.domain;
    fr_cfg.trigger_level = clio::level::error;
    fr_cfg.post_trigger_records = 2U;
    if (!clio::ok(fr.format({g_fr_mem, sizeof g_fr_mem}, fr_cfg)))
    {
        return 1;
    }

    // 3. Persistent Flash Journal for fault records
    daq_flash flash;
    clio::journal::journal journal(flash);
    clio::journal::config j_cfg{};
    j_cfg.journal_id = 0x15DA0001U;
    j_cfg.scratch = {g_journal_scratch, sizeof g_journal_scratch};
    if (!clio::ok(journal.format(j_cfg)))
    {
        return 1;
    }

    clio::sinks::dispatcher dispatch;
    if (!clio::ok(dispatch.init(ring)))
    {
        return 1;
    }
    daq_pipeline_sink_ctx router_ctx{&fr, &journal, 0U, 0U};
    clio::sinks::callback_sink router(&daq_record_router, &router_ctx);
    if (!clio::ok(dispatch.attach(router)))
    {
        return 1;
    }

    // 4. Bounded Metrics Registry
    clio::metrics::registry metrics_reg;
    if (!clio::ok(metrics_reg.init(g_metric_slots, 6U)))
    {
        return 1;
    }
    static constexpr std::int64_t k_dma_bounds[3] = {50, 150, 500};
    clio::metrics::metric_descriptor d_batches{};
    d_batches.name = "daq_batches_total";
    d_batches.type = clio::metrics::metric_type::counter;
    clio::metrics::metric_descriptor d_temp{};
    d_temp.name = "adc_temp_mc";
    d_temp.type = clio::metrics::metric_type::gauge;
    clio::metrics::metric_descriptor d_dma{};
    d_dma.name = "dma_latency_us";
    d_dma.type = clio::metrics::metric_type::histogram;
    d_dma.bounds = k_dma_bounds;
    d_dma.bound_count = 3U;

    clio::metrics::counter m_batches;
    clio::metrics::gauge m_temp;
    clio::metrics::histogram m_dma;
    if (!clio::ok(metrics_reg.add(d_batches, m_batches)) ||
        !clio::ok(metrics_reg.add(d_temp, m_temp)) ||
        !clio::ok(metrics_reg.add(d_dma, m_dma, g_dma_hist_buckets.buckets, 4U)))
    {
        return 1;
    }

    // 5. Scoped Profiler
    clio::profile::profiler prof;
    if (!clio::ok(prof.init(g_prof_table, 6U, g_prof_stack, 6U, &clock)))
    {
        return 1;
    }
    clio::profile::install(&prof);
    clio::profile::set_enabled(true);

    // Continuous DAQ acquisition loop (8 batches; batch 5 injects an ADC overrun fault).
    for (std::uint32_t batch = 0; batch < 8U; ++batch)
    {
        acquire_batch(batch);
        process_fft(batch);

        m_batches.inc();
        m_temp.set(24000 + static_cast<std::int64_t>(batch * 250U));
        m_dma.record(static_cast<std::int64_t>(40U + batch * 30U));

        CLIO_EVENT(daq_batch_done, batch, 256U);
        if (batch == 5U)
        {
            CLIO_ERROR("ADC FIFO overrun detected on batch {}", batch);
        }
        while (dispatch.drain(16U) != 0U)
        {
        }
    }

    const clio::metrics::export_result m_exp = clio::metrics::export_all(logger, metrics_reg);
    const clio::profile::export_result p_exp = clio::profile::export_all(logger, prof);
    while (dispatch.drain(32U) != 0U)
    {
    }
    if (!clio::ok(dispatch.flush()) || !clio::ok(journal.sync()))
    {
        return 1;
    }

    std::uint32_t persisted_records = 0U;
    if (!clio::ok(journal.for_each({g_journal_payload, sizeof g_journal_payload}, &count_journal_cb,
                                   &persisted_records)))
    {
        return 1;
    }

    std::printf("DAQ Summary: total_records=%u metrics_exported=%u profiles_exported=%u "
                "fr_frozen=%d journal_alerts=%u\n",
                router_ctx.total_records, m_exp.exported, p_exp.exported, fr.frozen() ? 1 : 0,
                persisted_records);

    clio::profile::install(nullptr);
    clio::log::install(nullptr);
    return (m_exp.exported == 3U && p_exp.exported == 2U && fr.frozen() && persisted_records == 1U)
               ? 0
               : 1;
}
