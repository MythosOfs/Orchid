// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>

#include "common/logging.h"
#include "core/hardware_properties.h"

namespace Core::Memory::ReadbackDiagnostics {

enum class Caller : size_t { ReadBlock, CopyBlock, InvalidateDataCache, ScalarRead, Count };
enum class Event : size_t {
    HostGate,
    HostEligible,
    HostHit,
    HostMiss,
    FastmemFallback,
    MultiAliasFallback,
    OtherFallback,
    AreaHit,
    AreaMiss,
    GpuPage,
    GpuFallback,
    GpuCore,
    RememberRejected,
    CoreCacheHit,
    Count,
};

inline bool Enabled() {
    static const bool enabled = std::getenv("EDEN_NX2_READBACK_DIAGNOSTICS") != nullptr;
    return enabled;
}

struct Counts {
    u64 calls{};
    u64 bytes{};
    std::array<u64, static_cast<size_t>(Event::Count)> events{};
    std::array<u64, 5> aliases{};
    u64 samples{};
    u64 sampled_ns{};
};

struct State {
    using Clock = std::chrono::steady_clock;
    static constexpr size_t CoreSlots = Hardware::NUM_CPU_CORES + 1;
    static constexpr u64 SampleStride = 1024;
    std::array<Counts, static_cast<size_t>(Caller::Count) * CoreSlots> rows{};
    u64 sequence{};
    Clock::time_point last_report = Clock::now();

    void Report(Clock::time_point now) {
        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_report).count();
        if (elapsed_ms < 10000) {
            return;
        }
        constexpr std::array names{"ReadBlock", "CopyBlock", "InvalidateDataCache", "Read<T>"};
        const auto thread = std::hash<std::thread::id>{}(std::this_thread::get_id());
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            if (row.calls == 0) {
                continue;
            }
            const size_t core = i % CoreSlots;
            LOG_INFO(HW_Memory,
                     "ReadbackDiag thread={} interval_ms={} caller={} guestcore={} core={} calls={} "
                     "requested_bytes={} events[host_gate,host_eligible,host_hit,host_miss,"
                     "fastmem_fallback,multialias_fallback,other_fallback,area_hit,area_miss,"
                     "gpu_page,gpu_fallback,gpu_core,remember_rejected,core_cache_hit]=[{}] aliases[0,1,2,3,4+]=[{}] "
                     "sample_fraction=1/{} samples={} sampled_ns={}",
                     thread, elapsed_ms, names[i / CoreSlots], core < Hardware::NUM_CPU_CORES,
                     core, row.calls, row.bytes, fmt::join(row.events, ","),
                     fmt::join(row.aliases, ","), SampleStride, row.samples, row.sampled_ns);
        }
        rows = {};
        last_report = now;
    }
};

inline State& ThreadState() {
    thread_local State state;
    return state;
}

class Scope {
public:
    explicit Scope(Caller caller_, size_t size_) : caller{caller_}, size{size_} {
        if (Enabled()) {
            state = &ThreadState();
            sampled = (state->sequence++ % State::SampleStride) == 0;
            if (sampled) {
                start = State::Clock::now();
            }
        }
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    void BindCore(size_t core) {
        if (state) {
            const size_t slot = core < Hardware::NUM_CPU_CORES ? core : Hardware::NUM_CPU_CORES;
            row = &state->rows[static_cast<size_t>(caller) * State::CoreSlots + slot];
            ++row->calls;
            row->bytes += size;
        }
    }

    void Add(Event event) {
        if (row) {
            ++row->events[static_cast<size_t>(event)];
        }
    }

    void SetAliases(size_t count) {
        if (row) {
            aliases = count;
        }
    }

    void AddAlias() {
        if (row) {
            ++aliases;
        }
    }

    ~Scope() {
        if (!row) {
            return;
        }
        ++row->aliases[aliases < 4 ? aliases : 4];
        if (sampled) {
            const auto end = State::Clock::now();
            ++row->samples;
            row->sampled_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
            state->Report(end);
        }
    }

private:
    State* state{};
    Counts* row{};
    Caller caller;
    size_t size;
    size_t aliases{};
    bool sampled{};
    State::Clock::time_point start{};
};

} // namespace Core::Memory::ReadbackDiagnostics

namespace VideoCommon::ReadbackDiagnostics {

enum class Event : size_t {
    OrderedRead,
    FlushArea,
    TextureReadback,
    BufferReadback,
    QueryReadback,
    DownloadStaging,
    DeferredDownloadStaging,
    UploadStaging,
    BufferFinish,
    Submit,
    DeviceFinish,
    Count,
};

inline constexpr std::array<const char*, static_cast<size_t>(Event::Count)> names{
    "ordered_read", "flush_area", "texture_readback", "buffer_readback", "query_readback",
    "download_staging", "deferred_download_staging", "upload_staging", "buffer_finish",
    "submit", "device_finish",
};

using Core::Memory::ReadbackDiagnostics::Enabled;

struct Measurement {
    u64 calls{};
    u64 bytes{};
    u64 samples{};
    u64 sampled_ns{};
};

struct ThreadData {
    std::array<Measurement, static_cast<size_t>(Event::Count)> events{};
    std::chrono::steady_clock::time_point begin{};
    size_t depth{};
    bool report_due{};
};

inline thread_local ThreadData data;

class Scope {
public:
    explicit Scope(Event event_, u64 bytes = 0) : event{event_}, enabled{Enabled()} {
        if (!enabled) {
            return;
        }
        ++data.depth;
        auto& measurement = data.events[static_cast<size_t>(event)];
        measurement.bytes += bytes;
        sampled = (measurement.calls++ & 255) == 0;
        if (sampled) {
            start = std::chrono::steady_clock::now();
            if (data.begin == std::chrono::steady_clock::time_point{}) {
                data.begin = start;
            }
        }
    }

    ~Scope() {
        if (!enabled) {
            return;
        }
        if (sampled) {
            const auto now = std::chrono::steady_clock::now();
            auto& measurement = data.events[static_cast<size_t>(event)];
            ++measurement.samples;
            measurement.sampled_ns +=
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - start).count();
            data.report_due |= now - data.begin >= std::chrono::seconds{10};
        }
        if (--data.depth != 0 || !data.report_due) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        std::string summary;
        for (size_t i = 0; i < data.events.size(); ++i) {
            const auto& value = data.events[i];
            if (value.calls != 0) {
                summary += fmt::format(" | {} calls={} bytes={} samples={} sampled_ns={}", names[i],
                                       value.calls, value.bytes, value.samples, value.sampled_ns);
            }
        }
        LOG_INFO(HW_GPU, "ReadbackDiag window_ns={}{}",
                 std::chrono::duration_cast<std::chrono::nanoseconds>(now - data.begin).count(),
                 summary);
        data = {};
        data.begin = now;
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Event event;
    bool enabled;
    bool sampled{};
    std::chrono::steady_clock::time_point start{};
};

}
