// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Mrunmoy <mrunmoy@gmail.com>

// Binary record producer shared by logging, events and the stdio / syslog bridges.
//
// A logger encodes records into an injected ring. It never formats text, never allocates and
// never blocks. Formatting is deferred to a consumer (sink) or the host decoder.

#pragma once

#include "clio/buffer/ring.hpp"
#include "clio/core/clock.hpp"
#include "clio/core/descriptor.hpp"
#include "clio/core/types.hpp"
#include "clio/core/wire.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace clio::log
{

#if CLIO_STATS_64BIT
using stat_counter_t = std::uint64_t;
#else
using stat_counter_t = std::uint32_t;
#endif

struct logger_stats
{
    stat_counter_t emitted = 0;
    stat_counter_t dropped = 0;          // ring full or record rejected
    stat_counter_t truncated = 0;        // emitted with shortened arguments
    stat_counter_t priority_dropped = 0; // dropped records at or above priority_level
};

// Runtime thresholds and optional 1-in-N sampling. Only instrumentation compiled in can be
// enabled here.
class filter
{
public:
    static constexpr std::uint8_t k_inherit = 0xFF;
    static constexpr std::uint32_t k_sample_inherit = 0;

    filter() noexcept
    {
        for (std::size_t i = 0; i <= CLIO_MAX_MODULES; ++i)
        {
            m_module[i].store(k_inherit, std::memory_order_relaxed);
            m_module_sample[i].store(k_sample_inherit, std::memory_order_relaxed);
            m_module_counter[i].store(0, std::memory_order_relaxed);
        }
    }

    void set_global(level l) noexcept
    {
        m_global.store(static_cast<std::uint8_t>(l), std::memory_order_relaxed);
    }
    // index: dense module index from the generated configuration (0 = unregistered modules).
    status set_module(std::uint16_t index, level l) noexcept
    {
        if (index > CLIO_MAX_MODULES)
        {
            return status::invalid_argument;
        }
        m_module[index].store(static_cast<std::uint8_t>(l), std::memory_order_relaxed);
        return status::ok;
    }
    status clear_module(std::uint16_t index) noexcept
    {
        if (index > CLIO_MAX_MODULES)
        {
            return status::invalid_argument;
        }
        m_module[index].store(k_inherit, std::memory_order_relaxed);
        return status::ok;
    }

    // Optional 1-in-N runtime sampling. every_n <= 1 admits every record that passes the level
    // threshold; every_n > 1 admits 1 out of every N passing records.
    void set_global_sample(std::uint32_t every_n) noexcept
    {
        m_global_sample.store(every_n == 0U ? 1U : every_n, std::memory_order_relaxed);
        m_global_counter.store(0, std::memory_order_relaxed);
    }
    status set_module_sample(std::uint16_t index, std::uint32_t every_n) noexcept
    {
        if (index > CLIO_MAX_MODULES)
        {
            return status::invalid_argument;
        }
        m_module_sample[index].store(every_n == 0U ? 1U : every_n, std::memory_order_relaxed);
        m_module_counter[index].store(0, std::memory_order_relaxed);
        return status::ok;
    }
    status clear_module_sample(std::uint16_t index) noexcept
    {
        if (index > CLIO_MAX_MODULES)
        {
            return status::invalid_argument;
        }
        m_module_sample[index].store(k_sample_inherit, std::memory_order_relaxed);
        m_module_counter[index].store(0, std::memory_order_relaxed);
        return status::ok;
    }

    [[nodiscard]] bool admits(std::uint16_t index, std::uint8_t lvl) const noexcept
    {
        std::uint8_t t =
            index <= CLIO_MAX_MODULES ? m_module[index].load(std::memory_order_relaxed) : k_inherit;
        if (t == k_inherit)
        {
            t = m_global.load(std::memory_order_relaxed);
        }
        if (lvl < t)
        {
            return false;
        }
        std::uint32_t rate = index <= CLIO_MAX_MODULES
                                 ? m_module_sample[index].load(std::memory_order_relaxed)
                                 : k_sample_inherit;
        if (rate != k_sample_inherit)
        {
            if (rate <= 1U)
            {
                return true;
            }
            return (m_module_counter[index].fetch_add(1U, std::memory_order_relaxed) % rate) == 0U;
        }
        rate = m_global_sample.load(std::memory_order_relaxed);
        if (rate <= 1U)
        {
            return true;
        }
        return (m_global_counter.fetch_add(1U, std::memory_order_relaxed) % rate) == 0U;
    }

private:
    std::atomic<std::uint8_t> m_global{0};
    std::atomic<std::uint8_t> m_module[CLIO_MAX_MODULES + 1];
    std::atomic<std::uint32_t> m_global_sample{1};
    mutable std::atomic<std::uint32_t> m_global_counter{0};
    std::atomic<std::uint32_t> m_module_sample[CLIO_MAX_MODULES + 1];
    mutable std::atomic<std::uint32_t> m_module_counter[CLIO_MAX_MODULES + 1];
};

class logger
{
public:
    static_assert(CLIO_MAX_EVENT_SIZE >= 32 && CLIO_MAX_EVENT_SIZE <= 65551,
                  "CLIO_MAX_EVENT_SIZE must be in [32, 65551]");

    logger() noexcept = default;
    logger(const logger&) = delete;
    logger& operator=(const logger&) = delete;

    status init(buffer::mpsc_ring& ring, const clock_source* clock = nullptr,
                const context_source* context = nullptr) noexcept
    {
        m_ring = &ring;
        m_clock = clock;
        m_context = context;
        return status::ok;
    }

    // Severity at or above which a record may use the ring's priority reserve.
    void set_priority_level(level l) noexcept
    {
        m_priority_level.store(static_cast<std::uint8_t>(l), std::memory_order_relaxed);
    }

    [[nodiscard]] std::uint32_t next_sequence() noexcept
    {
        return m_sequence.fetch_add(1, std::memory_order_relaxed);
    }

    // Encodes and publishes one record. Arguments that do not fit CLIO_MAX_EVENT_SIZE are
    // dropped from the end and the record is flagged truncated.
    template <class... A>
    status emit(const detail::site& s, const A&... args) noexcept
    {
        std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
        wire::writer w(buf, sizeof buf);
        wire::header h{};
        h.k = s.k;
        h.lvl = s.lvl;
        h.module = s.module;
        h.event_id = s.event_id;
        h.sequence = next_sequence();
        wire::optional_fields o{};
        fill_optional(h, o);
        wire::write_header(w, h);
        wire::write_optional(w, h, o);
        std::uint8_t argc = 0;
        bool truncated = false;
        [[maybe_unused]] bool full = false;
        (encode_one(w, args, argc, truncated, full), ...);
        return publish(buf, w.size(), argc, truncated);
    }

    // Pre-formatted text (stdio / iostream / syslog bridges). Text longer than the record limit
    // is truncated and flagged.
    status emit_text(std::uint16_t module, level l, std::uint32_t event_id,
                     std::string_view text) noexcept
    {
        std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
        wire::writer w(buf, sizeof buf);
        wire::header h{};
        h.k = wire::kind::text;
        h.lvl = static_cast<std::uint8_t>(l);
        h.module = module;
        h.event_id = event_id;
        h.sequence = next_sequence();
        wire::optional_fields o{};
        fill_optional(h, o);
        wire::write_header(w, h);
        wire::write_optional(w, h, o);
        constexpr auto uleb_size = [](std::size_t v) noexcept -> std::size_t
        {
            std::size_t bytes = 1;
            while (v >= 0x80U)
            {
                v >>= 7U;
                ++bytes;
            }
            return bytes;
        };
        const std::size_t rem = w.remaining();
        std::size_t room = 0;
        if (rem >= 2)
        {
            const std::size_t max_overhead = 1U + uleb_size(rem - 2U);
            room = rem > max_overhead ? rem - max_overhead : 0;
            while (room < rem && (1U + uleb_size(room + 1U) + (room + 1U)) <= rem)
            {
                ++room;
            }
        }
        const std::size_t src_len = text.data() != nullptr ? text.size() : 0;
        const bool cut = src_len > room;
        const std::size_t n = cut ? room : src_len;
        w.u8(static_cast<std::uint8_t>(wire::tag::str));
        w.uleb(n);
        w.raw(text.data(), n);
        if (w.overflow())
        {
            count_drop(static_cast<std::uint8_t>(l));
            return status::no_space;
        }
        return publish(buf, w.size(), 1, cut);
    }

    // Publishes an already-encoded payload under a caller-built header (trace, metric, crash
    // summary records). `payload` follows the optional fields.
    status emit_raw(wire::header h, const void* payload, std::size_t len,
                    std::uint8_t argc) noexcept
    {
        if (len != 0 && payload == nullptr)
        {
            count_drop(h.lvl);
            return status::invalid_argument;
        }
        std::uint8_t buf[CLIO_MAX_EVENT_SIZE];
        wire::writer w(buf, sizeof buf);
        h.sequence = next_sequence();
        h.flags = 0;
        wire::optional_fields o{};
        fill_optional(h, o);
        wire::write_header(w, h);
        wire::write_optional(w, h, o);
        if (len > w.remaining())
        {
            count_drop(h.lvl);
            return status::no_space;
        }
        w.raw(payload, len);
        return publish(buf, w.size(), argc, false);
    }

    [[nodiscard]] logger_stats stats() const noexcept
    {
        return {m_emitted.load(std::memory_order_relaxed),
                m_dropped.load(std::memory_order_relaxed),
                m_truncated.load(std::memory_order_relaxed),
                m_priority_dropped.load(std::memory_order_relaxed)};
    }

    // Atomically snapshots and resets all counters to zero. Callers on 32-bit targets can invoke
    // this periodically to accumulate exact 64-bit totals without saturating or reconstructing
    // the logger.
    [[nodiscard]] logger_stats take_stats() noexcept
    {
        return {m_emitted.exchange(0, std::memory_order_relaxed),
                m_dropped.exchange(0, std::memory_order_relaxed),
                m_truncated.exchange(0, std::memory_order_relaxed),
                m_priority_dropped.exchange(0, std::memory_order_relaxed)};
    }

    [[nodiscard]] buffer::mpsc_ring* ring() const noexcept
    {
        return m_ring;
    }
    [[nodiscard]] const clock_source* clock() const noexcept
    {
        return m_clock;
    }

private:
    static void increment_stat(std::atomic<stat_counter_t>& c) noexcept
    {
#if CLIO_STATS_64BIT
        c.fetch_add(1, std::memory_order_relaxed);
#else
        saturating_increment(c);
#endif
    }

    void count_drop(std::uint8_t lvl) noexcept
    {
        increment_stat(m_dropped);
        if (lvl >= m_priority_level.load(std::memory_order_relaxed))
        {
            increment_stat(m_priority_dropped);
        }
    }

    void fill_optional(wire::header& h, wire::optional_fields& o) const noexcept
    {
        if (m_clock != nullptr && m_clock->valid())
        {
            h.flags |= wire::f_timestamp;
            o.timestamp = m_clock->now();
            o.clock_domain = m_clock->domain.id;
        }
        if (m_context != nullptr)
        {
            if (m_context->context_id != nullptr)
            {
                h.flags |= wire::f_context;
                o.context = m_context->context_id(m_context->ctx);
            }
            if (m_context->core_id != nullptr)
            {
                h.flags |= wire::f_core;
                o.core = m_context->core_id(m_context->ctx);
            }
            if (m_context->in_interrupt != nullptr && m_context->in_interrupt(m_context->ctx))
            {
                h.flags |= wire::f_interrupt;
            }
        }
    }

    status publish(std::uint8_t* buf, std::size_t size, std::uint8_t argc, bool truncated) noexcept
    {
        const bool high = buf[2] >= m_priority_level.load(std::memory_order_relaxed);
        if (m_ring == nullptr)
        {
            increment_stat(m_dropped);
            if (high)
            {
                increment_stat(m_priority_dropped);
            }
            return status::detached;
        }
        const auto body = static_cast<std::uint16_t>(size - wire::k_header_size);
        buf[1] = static_cast<std::uint8_t>(
            buf[1] | (truncated ? std::uint8_t{wire::f_truncated} : std::uint8_t{0}));
        buf[3] = argc;
        buf[6] = static_cast<std::uint8_t>(body);
        buf[7] = static_cast<std::uint8_t>(body >> 8U);
        buffer::reservation r = m_ring->reserve(static_cast<std::uint32_t>(size), high);
        if (!r)
        {
            increment_stat(m_dropped);
            if (high)
            {
                increment_stat(m_priority_dropped);
            }
            return status::no_space;
        }
        std::memcpy(r.data, buf, size);
        if (m_ring->commit(r) != status::ok)
        {
            increment_stat(m_dropped);
            if (high)
            {
                increment_stat(m_priority_dropped);
            }
            return status::no_space;
        }
        increment_stat(m_emitted);
        if (truncated)
        {
            increment_stat(m_truncated);
            return status::truncated;
        }
        return status::ok;
    }

    // Encodes one argument if it fits completely; otherwise marks truncation and stops adding
    // further arguments. Shortening a string/bytes argument sets `truncated` without setting
    // `full`, so subsequent arguments that still fit are preserved.
    template <class T>
    static void encode_one(wire::writer& w, const T& v, std::uint8_t& argc, bool& truncated,
                           bool& full) noexcept
    {
        if (full || argc == 255U)
        {
            truncated = true;
            full = true;
            return;
        }
        std::uint8_t tmp[CLIO_MAX_STRING_ARG + 16];
        wire::writer a(tmp, sizeof tmp);
        bool cut = false;
        encode_value(a, v, cut);
        if (a.size() > w.remaining() || a.overflow())
        {
            truncated = true;
            full = true;
            return;
        }
        w.raw(tmp, a.size());
        ++argc;
        truncated = truncated || cut;
    }

    static void encode_string(wire::writer& w, const char* s, std::size_t n, bool& cut) noexcept
    {
        if (s == nullptr)
        {
            s = "(null)";
            n = 6;
        }
        if (n > CLIO_MAX_STRING_ARG)
        {
            n = CLIO_MAX_STRING_ARG;
            cut = true;
        }
        w.u8(static_cast<std::uint8_t>(wire::tag::str));
        w.uleb(n);
        w.raw(s, n);
    }

    template <class T>
    static void encode_value(wire::writer& w, const T& v, bool& cut) noexcept
    {
        using U = std::remove_cvref_t<T>;
        if constexpr (std::is_same_v<U, bool>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::boolean));
            w.u8(v ? 1U : 0U);
        }
        else if constexpr (std::is_same_v<U, char>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::character));
            w.u8(static_cast<std::uint8_t>(v));
        }
        else if constexpr (std::is_enum_v<U>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::enumeration));
            w.sleb_zigzag(static_cast<std::int64_t>(v));
        }
        else if constexpr (std::is_integral_v<U> && std::is_unsigned_v<U>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::uint));
            w.uleb(static_cast<std::uint64_t>(v));
        }
        else if constexpr (std::is_integral_v<U>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::sint));
            w.sleb_zigzag(static_cast<std::int64_t>(v));
        }
        else if constexpr (std::is_same_v<U, float>)
        {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &v, sizeof bits);
            w.u8(static_cast<std::uint8_t>(wire::tag::f32));
            w.u32(bits);
        }
        else if constexpr (std::is_same_v<U, double>)
        {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &v, sizeof bits);
            w.u8(static_cast<std::uint8_t>(wire::tag::f64));
            w.u64(bits);
        }
        else if constexpr (std::is_same_v<U, std::string_view>)
        {
            encode_string(w, v.data() != nullptr ? v.data() : "", v.size(), cut);
        }
        else if constexpr (std::is_array_v<U>)
        {
            // String literal or char array: bounded scan, never past the array.
            std::size_t n = 0;
            while (n < std::extent_v<U> && v[n] != '\0')
            {
                ++n;
            }
            encode_string(w, v, n, cut);
        }
        else if constexpr (std::is_same_v<U, const char*> || std::is_same_v<U, char*>)
        {
            // Bounded scan: never reads more than CLIO_MAX_STRING_ARG + 1 bytes.
            std::size_t n = 0;
            if (v != nullptr)
            {
                while (n <= CLIO_MAX_STRING_ARG && v[n] != '\0')
                {
                    ++n;
                }
            }
            encode_string(w, v, n, cut);
        }
        else if constexpr (std::is_same_v<U, bytes_arg>)
        {
            std::size_t n = v.data != nullptr ? v.size : 0;
            if (n > CLIO_MAX_STRING_ARG)
            {
                n = CLIO_MAX_STRING_ARG;
                cut = true;
            }
            w.u8(static_cast<std::uint8_t>(wire::tag::bytes));
            w.uleb(n);
            w.raw(v.data, n);
        }
        else if constexpr (std::is_pointer_v<U>)
        {
            w.u8(static_cast<std::uint8_t>(wire::tag::pointer));
            w.uleb(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(v)));
        }
    }

    buffer::mpsc_ring* m_ring = nullptr;
    const clock_source* m_clock = nullptr;
    const context_source* m_context = nullptr;
    std::atomic<std::uint8_t> m_priority_level{CLIO_LEVEL_ERROR};
    std::atomic<std::uint32_t> m_sequence{0};
    std::atomic<stat_counter_t> m_emitted{0};
    std::atomic<stat_counter_t> m_dropped{0};
    std::atomic<stat_counter_t> m_truncated{0};
    std::atomic<stat_counter_t> m_priority_dropped{0};
};

// Emits a session record (docs/EVENT_FORMAT.md): format version, build id (<= 32 bytes used),
// boot id and the clock domains whose ticks later records carry. Emit it first in every capture.
status emit_session(logger& l, bytes_view build_id, std::uint64_t boot_id,
                    const clock_domain* domains, std::size_t domain_count) noexcept;

// Process-wide logger used by the instrumentation macros. nullptr (the default) means records
// are discarded and counted in dropped_without_logger().
void install(logger* l) noexcept;
[[nodiscard]] logger* installed() noexcept;
[[nodiscard]] std::uint32_t dropped_without_logger() noexcept;

void install_filter(filter* f) noexcept;
[[nodiscard]] filter* installed_filter() noexcept;

namespace detail
{
void count_no_logger() noexcept;

[[nodiscard]] inline bool admit([[maybe_unused]] std::uint16_t module_index,
                                [[maybe_unused]] std::uint8_t lvl) noexcept
{
#if CLIO_ENABLE && CLIO_ENABLE_RUNTIME_FILTERING
    const filter* f = installed_filter();
    return f == nullptr || f->admits(module_index, lvl);
#else
    return true;
#endif
}

template <class... A>
inline void emit(const ::clio::detail::site& s, const A&... args) noexcept
{
    logger* l = installed();
    if (l == nullptr)
    {
        count_no_logger();
        return;
    }
    (void)l->emit(s, args...);
}
} // namespace detail

} // namespace clio::log
