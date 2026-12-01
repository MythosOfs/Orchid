// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/memory.h"
#include "shader_recompiler/exception.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/buffer_cache/indirect_buffer.h"
#include "video_core/buffer_cache/memory_tracker_base.h"
#include "video_core/compute_binding_diagnostic.h"
#include "video_core/control/channel_state.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/gpu.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace {
using VideoCommon::StorageBufferSizeRule;

struct FixtureRuntime;
struct FixtureBuffer : VideoCommon::BufferBase {
    std::vector<u8> bytes;
    FixtureBuffer(FixtureRuntime&, VideoCommon::NullBufferParams tag) : BufferBase(tag) {}
    FixtureBuffer(FixtureRuntime&, DAddr addr, u32 size, bool sparse)
        : BufferBase(addr, size), bytes(size), sparse(sparse) {}
    explicit FixtureBuffer(size_t size)
        : BufferBase(VideoCommon::NullBufferParams{}), bytes(size) {}
    bool sparse{};
    bool upload_only{};
    std::vector<std::pair<u64, u64>> marked;
    void MarkUsage(u64 offset, u64 size) {
        marked.emplace_back(offset, size);
    }
    const FixtureBuffer* Handle() const {
        return this;
    }
};
struct FixtureStage {
    std::shared_ptr<FixtureBuffer> buffer;
    size_t offset{};
    std::span<u8> mapped_span;
    std::vector<u8> cpu_view;
    explicit FixtureStage(size_t size)
        : buffer(std::make_shared<FixtureBuffer>(size)), mapped_span(buffer->bytes) {}
    explicit FixtureStage(std::shared_ptr<FixtureBuffer> buffer_)
        : buffer(std::move(buffer_)), mapped_span(buffer->bytes) {}
};
struct FixtureRuntime {
    u32 GetStorageBufferAlignment() const {
        return 256;
    }
    u64 GetMaxStorageBufferRange() const {
        ++range_queries;
        return storage_buffer_range;
    }
    u64 storage_buffer_range{std::numeric_limits<u32>::max()};
    mutable u64 range_queries{};
    u64 overlap_pages_scanned{};
    bool PrefersSparseSources() const {
        return true;
    }
    bool BindMultiRangeStorageBuffer(u64 key, bool is_written) {
        multi_range_binds.emplace_back(key, is_written);
        return !multi_range_fail;
    }
    bool multi_range_fail{};
    std::vector<std::pair<u64, bool>> multi_range_binds;
    void ResetMultiRange() {
        multi_range_sources.clear();
    }
    void PushMultiRangeSource(const FixtureBuffer& buffer, u32 offset, u32 size) {
        multi_range_sources.emplace_back(buffer.CpuAddr(), offset, size);
    }
    void InvalidateMultiRange(u64 key) {
        invalidated_multi_range.push_back(key);
    }
    std::vector<std::tuple<u64, u32, u32>> multi_range_sources;
    std::vector<u64> invalidated_multi_range;
    void BindStorageBuffer(const FixtureBuffer& buffer, u32 offset, u32 size, bool is_written) {
        storage_binds.emplace_back(buffer.CpuAddr(), offset, size, is_written);
    }
    std::vector<std::tuple<u64, u32, u32, bool>> storage_binds;
    u32 GetUniformBufferAlignment() const {
        return 256;
    }
    void BindUniformBuffer(const FixtureBuffer&, u32, u32) {}
    std::span<u8> BindMappedUniformBuffer(u32, u32, u32 size) {
        mapped_uniform.assign(size, 0);
        return mapped_uniform;
    }
    std::vector<u8> mapped_uniform;
    template <class... Use>
    void BindTextureBuffer(const FixtureBuffer&, u32, u32, VideoCore::Surface::PixelFormat format,
                           Use&&...) {
        texel_formats.push_back(format);
    }
    template <class... Use>
    bool CanBindTextureBuffer(const FixtureBuffer&, u32, u32, VideoCore::Surface::PixelFormat,
                              Use&&...) {
        return !reject_texel;
    }
    std::vector<VideoCore::Surface::PixelFormat> texel_formats;
    bool reject_texel{};
    bool out_of_bounds{};
    std::vector<std::pair<u64, u64>> copied;
    struct DeferredStage {
        std::shared_ptr<FixtureBuffer> buffer;
        bool active{};
        u64 last_use_tick{};
    };
    u64 current_tick{};
    u64 gpu_tick{};
    u64 finishes = 0;
    std::vector<DeferredStage> deferred_stages;
    std::vector<size_t> allocation_ids;
    std::vector<size_t> freed_ids;
    FixtureStage DownloadStagingBuffer(size_t size, bool deferred = false) {
        if (!deferred) {
            return FixtureStage(size);
        }
        for (size_t i = 0; i < deferred_stages.size(); ++i) {
            auto& stage = deferred_stages[i];
            if (!stage.active && IsFree(stage.last_use_tick) && stage.buffer->bytes.size() >= size) {
                stage.active = true;
                allocation_ids.push_back(i);
                return FixtureStage(stage.buffer);
            }
        }
        FixtureStage stage(size);
        allocation_ids.push_back(deferred_stages.size());
        deferred_stages.push_back({stage.buffer, true});
        return stage;
    }
    void FreeDeferredStagingBuffer(FixtureStage& ref) {
        ReleaseDeferredStage(ref, current_tick);
    }
    void FreeCompletedDeferredStagingBuffer(FixtureStage& ref) {
        ReleaseDeferredStage(ref, 0);
    }
    void ReleaseDeferredStage(FixtureStage& ref, u64 last_use_tick) {
        const auto it = std::ranges::find_if(deferred_stages, [&](const auto& stage) {
            return stage.buffer == ref.buffer;
        });
        REQUIRE(it != deferred_stages.end());
        REQUIRE(it->active);
        it->active = false;
        it->last_use_tick = last_use_tick;
        freed_ids.push_back(static_cast<size_t>(it - deferred_stages.begin()));
    }
    bool noncoherent_uploads{};
    u32 empty_clears{};
    FixtureStage UploadStagingBuffer(size_t size) {
        FixtureStage stage(size);
        stage.buffer->upload_only = true;
        if (noncoherent_uploads) {
            std::fill(stage.buffer->bytes.begin(), stage.buffer->bytes.end(), u8{0xCD});
            stage.cpu_view.assign(size, u8{0xCD});
            stage.mapped_span = stage.cpu_view;
        }
        return stage;
    }
    void FlushStagingBuffer(FixtureStage& ref) {
        REQUIRE(ref.buffer->upload_only);
        if (!ref.cpu_view.empty()) {
            std::memcpy(ref.buffer->bytes.data() + ref.offset, ref.cpu_view.data(),
                        ref.cpu_view.size());
        }
    }
    bool report_memory_usage{};
    u64 device_memory_usage{};
    bool CanReportMemoryUsage() {
        return report_memory_usage;
    }
    u64 GetDeviceMemoryUsage() {
        return device_memory_usage;
    }
    template <class Buffers>
    void TickFrame(Buffers&) {}
    u64 GetDeviceLocalMemory() {
        return 0;
    }
    void Finish() {
        ++finishes;
    }
    u64 CurrentTick() {
        return current_tick;
    }
    bool IsFree(u64 tick) {
        return tick <= gpu_tick;
    }
    void Wait(u64) {}
    template <class... T>
    bool CanReorderUpload(T&&...) {
        return false;
    }
    void ClearBuffer(FixtureBuffer& b, u64 off, u64 size, u32 value) {
        REQUIRE((off % 4) == 0);
        REQUIRE((size % 4) == 0);
        empty_clears += size == 0;
        REQUIRE(off <= b.bytes.size());
        REQUIRE(size <= b.bytes.size() - off);
        for (u64 i = 0; i < size; i += sizeof(value)) {
            std::memcpy(b.bytes.data() + off + i, &value, sizeof(value));
        }
    }
    struct PendingCopy {
        std::shared_ptr<FixtureBuffer> dst_hold;
        std::shared_ptr<FixtureBuffer> src_hold;
        FixtureBuffer* dst;
        const FixtureBuffer* src;
        VideoCommon::BufferCopy copy;
    };
    void PreCopyBarrier() {}
    void PostCopyBarrier() {
        ++post_copy_barriers;
    }
    u64 post_copy_barriers{};
    template <class... Args>
    void BindIndexBuffer(Args&&...) {
        ++index_binds;
    }
    template <class Topology>
    void BindQuadIndexBuffer(Topology, u32 first, u32 count) {
        quad_index_binds.emplace_back(first, count);
    }
    void ReserveQuadIndirect() {}
    template <class Bindings>
    void BindVertexBuffers(Bindings& bindings) {
        vertex_binds += bindings.buffers.size();
    }
    template <class Bindings>
    void BindTransformFeedbackBuffers(Bindings&) {}
    template <class... Args>
    void BindArrayIndirect(Args&&...) {}
    u64 index_binds{};
    u64 vertex_binds{};
    std::vector<std::pair<u32, u32>> quad_index_binds;
    bool host_reads_need_barrier{};
    std::vector<PendingCopy> host_invisible;
    void HostReadBarrier() {
        for (const auto& p : host_invisible) {
            std::memcpy(p.dst->bytes.data() + p.copy.dst_offset,
                        p.src->bytes.data() + p.copy.src_offset, p.copy.size);
        }
        host_invisible.clear();
    }
    template <class C>
    void CopyBuffer(std::shared_ptr<FixtureBuffer>& dst, FixtureBuffer& src, const C& copies,
                    bool, bool reorder_upload = false) {
        REQUIRE_FALSE(dst->upload_only);
        for (const auto& c : copies) {
            QueueCopy(*dst, src, c, dst, {}, reorder_upload);
        }
    }
    template <class C>
    void CopyBuffer(FixtureBuffer& dst, std::shared_ptr<FixtureBuffer>& src, const C& copies,
                    bool barrier, bool reorder_upload = false) {
        if (src->upload_only) {
            REQUIRE(barrier);
        }
        REQUIRE_FALSE(dst.upload_only);
        for (const auto& c : copies) {
            QueueCopy(dst, *src, c, {}, src, reorder_upload);
        }
    }
    bool defer_copy_exec{};
    std::vector<PendingCopy> pending_copies;
    std::vector<PendingCopy> pending_uploads;
    void RunPendingCopies() {
        auto uploads = std::move(pending_uploads);
        auto pending = std::move(pending_copies);
        pending_uploads.clear();
        pending_copies.clear();
        for (const auto& p : uploads) {
            std::memcpy(p.dst->bytes.data() + p.copy.dst_offset,
                        p.src->bytes.data() + p.copy.src_offset, p.copy.size);
        }
        for (const auto& p : pending) {
            std::memcpy(p.dst->bytes.data() + p.copy.dst_offset,
                        p.src->bytes.data() + p.copy.src_offset, p.copy.size);
        }
    }
    void QueueCopy(FixtureBuffer& dst, FixtureBuffer& src, const VideoCommon::BufferCopy& c,
                   std::shared_ptr<FixtureBuffer> dst_hold,
                   std::shared_ptr<FixtureBuffer> src_hold, bool reorder_upload = false) {
        copied.emplace_back(src.CpuAddr(), c.src_offset);
        if (c.src_offset > src.bytes.size() || c.size > src.bytes.size() - c.src_offset ||
            c.dst_offset > dst.bytes.size() || c.size > dst.bytes.size() - c.dst_offset) {
            out_of_bounds = true;
            return;
        }
        if (host_reads_need_barrier && dst_hold) {
            host_invisible.push_back({std::move(dst_hold), std::move(src_hold), &dst, &src, c});
        } else if (defer_copy_exec) {
            (reorder_upload ? pending_uploads : pending_copies)
                .push_back({std::move(dst_hold), std::move(src_hold), &dst, &src, c});
        } else {
            std::memcpy(dst.bytes.data() + c.dst_offset, src.bytes.data() + c.src_offset,
                        c.size);
        }
    }
    template <class C>
    void CopyBuffer(FixtureBuffer& dst, FixtureBuffer& src, const C& copies, bool,
                    bool reorder_upload = false) {
        REQUIRE_FALSE(dst.upload_only);
        for (const auto& c : copies) {
            QueueCopy(dst, src, c, {}, {}, reorder_upload);
        }
    }
};
struct FixtureParams {
    using Buffer = FixtureBuffer;
    using Runtime = FixtureRuntime;
    using Async_Buffer = FixtureStage;
    using MemoryTracker = VideoCommon::MemoryTrackerBase<Tegra::MaxwellDeviceMemoryManager>;
    static constexpr bool IS_OPENGL = false, HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS = false,
                          HAS_FULL_INDEX_AND_PRIMITIVE_SUPPORT = false,
                          NEEDS_BIND_UNIFORM_INDEX = false, NEEDS_BIND_STORAGE_INDEX = false,
                          USE_MEMORY_MAPS = true, SEPARATE_IMAGE_BUFFER_BINDINGS = false,
                          USE_MEMORY_MAPS_FOR_UPLOADS = true;
};
struct NativeFixtureCache : VideoCommon::BufferCache<FixtureParams> {
    using VideoCommon::BufferCache<FixtureParams>::BufferCache;
    using VideoCommon::BufferCache<FixtureParams>::StorageBufferBinding;
    void SetAddressSpace(Tegra::MemoryManager& memory) {
        gpu_memory = &memory;
    }
    void SetKeplerCompute(Tegra::Engines::KeplerCompute* kepler) {
        kepler_compute = kepler;
    }
    void SetMaxwell3D(Tegra::Engines::Maxwell3D* maxwell) {
        maxwell3d = maxwell;
    }
    void EnableChannelState() {
        channel.emplace(0);
        channel_info.emplace(*channel);
        channel_state = &*channel_info;
    }
    VideoCommon::BufferCacheChannelInfo& Channel() {
        return *channel_info;
    }
    FixtureBuffer* ObtainWritten(u64 device_addr, u32 size) {
        return ObtainCPUBuffer(device_addr, size,
                               VideoCommon::ObtainBufferSynchronize::NoSynchronize,
                               VideoCommon::ObtainBufferOperation::MarkAsWritten).first;
    }
    FixtureBuffer* Obtain(u64 device_addr, u32 size) {
        return ObtainCPUBuffer(device_addr, size,
                               VideoCommon::ObtainBufferSynchronize::NoSynchronize,
                               VideoCommon::ObtainBufferOperation::DoNothing)
            .first;
    }
    FixtureBuffer* Probe(u64 device_addr, u32 size) {
        return ObtainCPUBuffer(device_addr, size,
                               VideoCommon::ObtainBufferSynchronize::NoSynchronize,
                               VideoCommon::ObtainBufferOperation::DoNothing)
            .first;
    }
    std::optional<Tegra::Control::ChannelState> channel;
    std::optional<VideoCommon::BufferCacheChannelInfo> channel_info;
};

template <class Cache>
bool TexelBindingsLegal(Cache& cache, bool compute) {
    if constexpr (requires { cache.CanBindComputeTextureBuffers(); }) {
        return compute ? cache.CanBindComputeTextureBuffers() : cache.CanBindStageTextureBuffers(0);
    } else {
        return true;
    }
}

struct BindingRasterizer : Null::RasterizerNull {
    using Null::RasterizerNull::RasterizerNull;
    std::function<void()> on_mapping_change;
    std::function<void()> on_dispatch;

    void DispatchCompute() override {
        if (on_dispatch) {
            on_dispatch();
        }
    }
    void ModifyGPUMemory(size_t, GPUVAddr, u64) override {
        if (on_mapping_change) {
            on_mapping_change();
        }
    }
};
}
