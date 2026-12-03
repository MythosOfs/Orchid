// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/query_cache/samples_streamer.h"

namespace {

using VideoCommon::QueryFlagBits;

constexpr u64 UNWRITTEN = 0xdead'beef'dead'beefULL;

class FakeBank : public VideoCommon::BankBase {
public:
    static constexpr size_t BANK_SIZE = 256;

    explicit FakeBank(size_t index_) : BankBase(BANK_SIZE), index{index_} {}

    void Reset() override {
        BankBase::Reset();
        samples.fill(0);
        host_results.fill(0);
        next_bank = 0;
    }

    void Sync(size_t start, size_t size, u64) {
        std::copy_n(samples.begin() + start, size, host_results.begin() + start);
    }

    const std::array<u64, BANK_SIZE>& GetResults() const {
        return host_results;
    }

    size_t GetIndex() const {
        return index;
    }

    size_t next_bank{};
    std::array<u64, BANK_SIZE> samples{};

private:
    std::array<u64, BANK_SIZE> host_results{};
    size_t index;
};

struct FakeGpu {
    bool writes_guest = true;
    size_t alignment = 4;
    FakeBank* active_bank{};
    size_t active_slot{};
    std::vector<std::function<void()>> operations;
    std::vector<u64> resolve;
    std::vector<u64> scan;
    u64 accumulation{};
    std::vector<std::pair<DAddr, u64>> staged;
    std::map<DAddr, u64> written;
};

struct FakeBackend {
    using Bank = FakeBank;

    explicit FakeBackend(FakeGpu& gpu_) : gpu{gpu_} {}

    void EmplaceBank(std::deque<FakeBank>& queue, size_t index) {
        queue.emplace_back(index);
    }

    void BeginQuery(FakeBank& bank, size_t slot) {
        REQUIRE(gpu.active_bank == nullptr);
        gpu.active_bank = &bank;
        gpu.active_slot = slot;
    }

    void EndQuery(FakeBank& bank, size_t slot) {
        REQUIRE(gpu.active_bank == &bank);
        REQUIRE(gpu.active_slot == slot);
        gpu.active_bank = nullptr;
    }

    void SyncOperation(std::function<void()>&& func) {
        gpu.operations.push_back(std::move(func));
    }

    u64 CurrentTick() const {
        return 0;
    }

    bool WritesGuestValues() const {
        return gpu.writes_guest;
    }

    size_t ScanAlignment() const {
        return gpu.alignment;
    }

    void PrepareResolve(size_t num_slots) {
        gpu.resolve.assign(num_slots, UNWRITTEN);
        gpu.scan.assign(num_slots, UNWRITTEN);
        gpu.staged.clear();
    }

    void CopySlots(FakeBank& bank, size_t start, size_t amount, size_t destination) {
        REQUIRE(destination + amount <= gpu.resolve.size());
        std::copy_n(bank.samples.begin() + start, amount, gpu.resolve.begin() + destination);
    }

    void ClearAccumulation() {
        gpu.accumulation = 0;
    }

    void Scan(size_t first, size_t count) {
        REQUIRE(first % gpu.alignment == 0);
        REQUIRE(first + count <= gpu.resolve.size());
        for (size_t i = first; i < first + count; i++) {
            REQUIRE(gpu.resolve[i] != UNWRITTEN);
            gpu.accumulation += gpu.resolve[i];
            gpu.scan[i] = gpu.accumulation;
        }
    }

    void CopyAccumulation(size_t destination) {
        gpu.scan.at(destination) = gpu.accumulation;
    }

    void Write(DAddr address, bool scanned, size_t slot) {
        gpu.staged.emplace_back(address, (scanned ? gpu.scan : gpu.resolve).at(slot));
    }

    void SyncWrites() {
        for (const auto& [address, value] : gpu.staged) {
            gpu.written[address] = value;
        }
        gpu.staged.clear();
    }

    FakeGpu& gpu;
};

using Streamer = VideoCommon::SamplesStreamer<FakeBackend>;

class Harness {
public:
    explicit Harness(bool writes_guest = true) {
        gpu.writes_guest = writes_guest;
    }

    void Slot(u64 samples) {
        streamer.StartCounter();
        gpu.active_bank->samples[gpu.active_slot] += samples;
        streamer.PauseCounter();
        total += samples;
    }

    void Slots(size_t count) {
        for (size_t i = 0; i < count; i++) {
            Slot(1);
        }
    }

    void Submit() {
        streamer.CloseCounter();
    }

    void Reset() {
        streamer.ResetCounter();
        total = 0;
    }

    void Report(DAddr address) {
        VideoCommon::StreamerInterface& base = streamer;
        const size_t id = base.WriteCounter(address, false, 0, std::nullopt);
        expected[address] = total;
        gpu.operations.push_back([this, &base, id, address] {
            auto* query = base.GetQuery(id);
            REQUIRE(True(query->flags & QueryFlagBits::IsFinalValueSynced));
            query->value += base.GetAmendValue();
            base.SetAccumulationValue(query->value);
            cpu[address] = query->value;
            base.Free(id);
        });
    }

    void Fence() {
        if (streamer.HasPendingSync()) {
            streamer.PresyncWrites();
            streamer.SyncWrites();
        }
        const bool pushed = streamer.HasUnsyncedQueries();
        if (pushed) {
            streamer.PushUnsyncedQueries();
            streamer.PopUnsyncedQueries();
        }
        auto operations = std::move(gpu.operations);
        gpu.operations.clear();
        for (auto& operation : operations) {
            operation();
        }
    }

    void CheckReports() {
        Fence();
        for (const auto& [address, value] : expected) {
            INFO("report " << address);
            CHECK(cpu.at(address) == value);
            if (gpu.writes_guest) {
                CHECK(gpu.written.at(address) == value);
            } else {
                CHECK(gpu.written.empty());
            }
        }
    }

    FakeGpu gpu;
    Streamer streamer{0, gpu};
    u64 total = 0;
    std::map<DAddr, u64> expected;
    std::map<DAddr, u64> cpu;
};

}

TEST_CASE("A report after an outgrown query's fold counts the folded slots on GPU and CPU",
          "[video_core][query_cache]") {
    Harness h;
    h.Reset();
    h.Slots(257);
    h.Submit();
    h.Slot(1);
    h.Report(0x100);
    h.CheckReports();
    CHECK(h.cpu.at(0x100) == 258);
}

TEST_CASE("Samples reports agree with the counted total around folds, syncs and resets",
          "[video_core][query_cache]") {
    Harness h;
    SECTION("report right after the fold") {
        h.Reset();
        h.Slots(257);
        h.Submit();
        h.Report(0x100);
        h.Slot(2);
        h.Report(0x108);
    }
    SECTION("several folds") {
        h.Reset();
        for (int i = 0; i < 3; i++) {
            h.Slots(257);
            h.Submit();
        }
        h.Slot(2);
        h.Report(0x100);
    }
    SECTION("a fold synced before the next report") {
        h.Reset();
        h.Slot(5);
        h.Report(0x100);
        h.Slots(257);
        h.Submit();
        h.Fence();
        h.Slot(1);
        h.Report(0x108);
    }
    SECTION("a reset after a folded prefix") {
        h.Reset();
        h.Slots(257);
        h.Submit();
        h.Slot(5);
        h.Report(0x100);
        h.Reset();
        h.Slot(3);
        h.Report(0x108);
    }
    SECTION("a reset after a synced prefix") {
        h.Reset();
        h.Slot(9);
        h.Report(0x100);
        h.Fence();
        h.Reset();
        h.Report(0x108);
        h.Slot(3);
        h.Report(0x110);
    }
    SECTION("single-slot reports across a sync") {
        h.Reset();
        h.Slot(5);
        h.Report(0x100);
        h.Fence();
        h.Slot(3);
        h.Report(0x108);
    }
    SECTION("slots counted after the last report of a window") {
        h.Reset();
        h.Slot(2);
        h.Report(0x100);
        h.Slot(3);
        h.Fence();
        h.Report(0x108);
        h.Slot(1);
        h.Report(0x110);
    }
    SECTION("one reset per object") {
        h.Reset();
        h.Slot(4);
        h.Report(0x100);
        h.Reset();
        h.Slot(7);
        h.Report(0x108);
        h.Reset();
        h.Slot(2);
        h.Slot(6);
        h.Report(0x110);
        h.Reset();
        h.Slot(1);
        h.Report(0x118);
        h.Fence();
        h.Slot(1);
        h.Report(0x120);
    }
    h.CheckReports();
}

TEST_CASE("Random samples counter sequences report the total counted since the last reset",
          "[video_core][query_cache]") {
    for (const bool writes_guest : {true, false}) {
        for (u32 seed = 1; seed <= 40; seed++) {
            INFO("seed " << seed << " writes_guest " << writes_guest);
            Harness h{writes_guest};
            std::mt19937 random{seed};
            DAddr address = 0x1000;
            for (int step = 0; step < 400; step++) {
                const u32 roll = random() % 100;
                if (roll < 55) {
                    h.Slot(random() % 4);
                } else if (roll < 60) {
                    h.Slots(200 + random() % 120);
                } else if (roll < 72) {
                    h.Submit();
                } else if (roll < 82) {
                    h.Report(address);
                    address += 8;
                } else if (roll < 90) {
                    h.Fence();
                } else {
                    h.Reset();
                }
            }
            h.CheckReports();
        }
    }
}

TEST_CASE("Single-slot reports from zero resolve without scan padding", "[video_core][query_cache]") {
    Harness h;
    h.Reset();
    h.Slot(2);
    h.Slot(3);
    h.Report(0x80);
    h.Fence();
    constexpr size_t reports = 8;
    for (size_t i = 0; i < reports; i++) {
        h.Reset();
        h.Slot(i + 1);
        h.Report(0x100 + i * 8);
    }
    h.Fence();
    CHECK(h.gpu.resolve.size() <= reports + h.gpu.alignment - 1);
    h.CheckReports();
}

TEST_CASE("Folding an outgrown query releases its banks", "[video_core][query_cache]") {
    Harness h;
    h.Reset();
    for (int i = 0; i < 64; i++) {
        h.Slots(257);
        h.Submit();
        h.Fence();
    }
    h.Slot(1);
    h.Report(0x100);
    h.CheckReports();
    CHECK(h.streamer.BankCount() <= 4);
}
