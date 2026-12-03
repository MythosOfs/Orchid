// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "common/common_types.h"
#include "common/container/unordered_map.h"
#include "video_core/query_cache/bank_base.h"
#include "video_core/query_cache/query_base.h"
#include "video_core/query_cache/query_stream.h"

namespace VideoCommon {

template <typename Backend>
class SamplesStreamer : public SimpleStreamer<HostQueryBase> {
    using Bank = typename Backend::Bank;

public:
    template <typename... Args>
    explicit SamplesStreamer(size_t id_, Args&&... args)
        : SimpleStreamer<HostQueryBase>(id_), backend{std::forward<Args>(args)...} {}

    void StartCounter() override {
        if (has_started) {
            return;
        }
        ReserveHostQuery();
        backend.BeginQuery(*current_bank, current_bank_slot);
        has_started = true;
    }

    void PauseCounter() override {
        if (!has_started) {
            return;
        }
        backend.EndQuery(*current_bank, current_bank_slot);
        has_started = false;
    }

    void ResetCounter() override {
        PauseCounter();
        AbandonCurrentQuery();
        backend.SyncOperation([this] {
            amend_value = 0;
            accumulation_value = 0;
        });
        segment_from_zero = true;
    }

    void CloseCounter() override {
        PauseCounter();
        if (current_query && current_query->size_slots > Bank::BANK_SIZE) {
            if (backend.WritesGuestValues()) {
                const size_t marker = BuildQuery();
                ShareCurrentSpan(GetQuery(marker));
                pending_sync.push_back({marker, true, segment_from_zero});
            }
            segment_from_zero = false;
            CarryCurrentQuery();
        }
    }

    bool HasPendingSync() const override {
        return !pending_sync.empty();
    }

    void SyncWrites() override {
        backend.SyncWrites();
    }

    void PresyncWrites() override {
        if (pending_sync.empty()) {
            return;
        }
        PauseCounter();
        const std::vector<Segment> segments = PlanSegments();
        backend.PrepareResolve(segments.back().first + segments.back().length);
        bool known_zero = accumulation_known_zero;
        for (const Segment& segment : segments) {
            ResolveSegment(segment, known_zero);
        }
        accumulation_known_zero = known_zero;
        for (const SyncEvent& event : pending_sync) {
            if (event.carry) {
                Free(event.query);
            }
        }
        pending_sync.clear();
        if (current_query) {
            segment_from_zero = false;
        }
        CarryCurrentQuery();
    }

    size_t WriteCounter(DAddr address, bool has_timestamp, u32 value,
                        [[maybe_unused]] std::optional<u32> subreport) override {
        PauseCounter();
        auto index = BuildQuery();
        auto* new_query = GetQuery(index);
        new_query->guest_address = address;
        new_query->value = 0;
        new_query->flags &= ~QueryFlagBits::IsOrphan;
        if (has_timestamp) {
            new_query->flags |= QueryFlagBits::HasTimestamp;
        }
        if (backend.WritesGuestValues()) {
            pending_sync.push_back({index, false, segment_from_zero});
        }
        if (!current_query) {
            new_query->flags |= QueryFlagBits::IsFinalValueSynced;
            return index;
        }
        ShareCurrentSpan(new_query);
        pending_flush_queries.push_back(index);
        return index;
    }

    bool HasUnsyncedQueries() const override {
        return !pending_flush_queries.empty();
    }

    void PushUnsyncedQueries() override {
        PauseCounter();
        current_bank->Close();
        {
            std::scoped_lock lk(flush_guard);
            pending_flush_sets.emplace_back(std::move(pending_flush_queries));
            pending_flush_ticks.push_back(backend.CurrentTick());
        }
    }

    void PopUnsyncedQueries() override {
        std::vector<size_t> current_flush_queries;
        u64 written_tick;
        {
            std::scoped_lock lk(flush_guard);
            current_flush_queries = std::move(pending_flush_sets.front());
            pending_flush_sets.pop_front();
            written_tick = pending_flush_ticks.front();
            pending_flush_ticks.pop_front();
        }
        ApplyBanksWideOp(current_flush_queries, [written_tick](Bank* bank, size_t start, size_t amount) {
            bank->Sync(start, amount, written_tick);
        });
        for (auto q : current_flush_queries) {
            auto* query = GetQuery(q);
            u64 total = 0;
            ApplyBankOp(query, [&total](Bank* bank, size_t start, size_t amount) {
                const auto& results = bank->GetResults();
                for (size_t i = 0; i < amount; i++) {
                    total += results[start + i];
                }
            });
            query->value = total;
            query->flags |= QueryFlagBits::IsFinalValueSynced;
        }
    }

    void Free(size_t query_id) override {
        std::scoped_lock lk(guard);
        auto* query = GetQuery(query_id);
        ApplyBankOp(query, [](Bank* bank, size_t start, size_t amount) {
            bank->CloseReference(amount);
        });
        ReleaseQuery(query_id);
    }

    size_t BankCount() const {
        return bank_pool.BankCount();
    }

private:
    struct SyncEvent {
        size_t query;
        bool carry;
        bool zero_base;
    };

    struct Segment {
        size_t begin;
        size_t end;
        const HostQueryBase* span;
        bool carry;
        bool zero_base;
        size_t first;
        size_t length;
    };

    static bool SameStart(const HostQueryBase* lhs, const HostQueryBase* rhs) {
        return lhs->size_slots != 0 && rhs->size_slots != 0 && lhs->start_bank_id == rhs->start_bank_id &&
               lhs->start_slot == rhs->start_slot;
    }

    std::vector<Segment> PlanSegments() {
        std::vector<Segment> segments;
        for (size_t i = 0; i < pending_sync.size(); i++) {
            const SyncEvent& event = pending_sync[i];
            const HostQueryBase* query = GetQuery(event.query);
            if (!segments.empty() && !segments.back().carry && SameStart(segments.back().span, query)) {
                Segment& segment = segments.back();
                segment.end = i + 1;
                segment.carry = event.carry;
                if (query->size_slots > segment.span->size_slots) {
                    segment.span = query;
                }
                continue;
            }
            segments.push_back({i, i + 1, query, event.carry, event.zero_base, 0, 0});
        }
        if (current_query) {
            if (!segments.empty() && !segments.back().carry && SameStart(segments.back().span, current_query)) {
                segments.back().span = current_query;
                segments.back().carry = true;
            } else {
                segments.push_back({pending_sync.size(), pending_sync.size(), current_query, true,
                                    segment_from_zero, 0, 0});
            }
        }
        const size_t alignment = backend.ScanAlignment();
        size_t next = 0;
        bool known_zero = accumulation_known_zero;
        for (Segment& segment : segments) {
            known_zero = known_zero || segment.zero_base;
            segment.length = (std::max<size_t>)(segment.span->size_slots, 1);
            if (IsScanned(segment, known_zero)) {
                next = (next + alignment - 1) / alignment * alignment;
                known_zero = false;
            }
            segment.first = next;
            next += segment.length;
        }
        return segments;
    }

    static bool IsScanned(const Segment& segment, bool known_zero) {
        return segment.span->size_slots != 0 && (segment.carry || !known_zero || segment.span->size_slots > 1);
    }

    void ResolveSegment(const Segment& segment, bool& known_zero) {
        if (segment.zero_base && !known_zero) {
            backend.ClearAccumulation();
            known_zero = true;
        }
        const bool scanned = IsScanned(segment, known_zero);
        size_t destination = segment.first;
        ApplyBankOp(segment.span, [&](Bank* bank, size_t start, size_t amount) {
            backend.CopySlots(*bank, start, amount, destination);
            destination += amount;
        });
        if (segment.span->size_slots == 0) {
            backend.CopyAccumulation(segment.first);
        } else if (scanned) {
            backend.Scan(segment.first, segment.length);
            known_zero = false;
        }
        for (size_t i = segment.begin; i < segment.end; i++) {
            if (pending_sync[i].carry) {
                continue;
            }
            auto* query = GetQuery(pending_sync[i].query);
            if (True(query->flags & (QueryFlagBits::IsRewritten | QueryFlagBits::IsInvalidated))) {
                continue;
            }
            query->flags |= QueryFlagBits::IsHostSynced;
            const size_t slot = segment.first + (std::max<size_t>)(query->size_slots, 1) - 1;
            backend.Write(query->guest_address, scanned || segment.span->size_slots == 0, slot);
        }
    }

    template <typename Func>
    void ApplyBankOp(const HostQueryBase* query, Func&& func) {
        size_t size_slots = query->size_slots;
        if (size_slots == 0) {
            return;
        }
        size_t bank_id = query->start_bank_id;
        size_t banks_set = query->size_banks;
        size_t start_slot = query->start_slot;
        for (size_t i = 0; i < banks_set; i++) {
            auto& the_bank = bank_pool.GetBank(bank_id);
            size_t amount = (std::min)(the_bank.Size() - start_slot, size_slots);
            func(&the_bank, start_slot, amount);
            bank_id = the_bank.next_bank - 1;
            start_slot = 0;
            size_slots -= amount;
        }
    }

    template <typename Func>
    void ApplyBanksWideOp(std::vector<size_t>& queries, Func&& func) {
        ::Common::unordered_map<size_t, std::pair<size_t, size_t>> indexer;
        for (auto q : queries) {
            auto* query = GetQuery(q);
            ApplyBankOp(query, [&indexer](Bank* bank, size_t start, size_t amount) {
                auto id_ = bank->GetIndex();
                auto pair = indexer.try_emplace(id_, (std::numeric_limits<size_t>::max)(),
                                                (std::numeric_limits<size_t>::min)());
                auto& current_pair = pair.first->second;
                current_pair.first = (std::min)(current_pair.first, start);
                current_pair.second = (std::max)(current_pair.second, amount + start);
            });
        }
        for (auto& cont : indexer) {
            func(&bank_pool.GetBank(cont.first), cont.second.first,
                 cont.second.second - cont.second.first);
        }
    }

    void ReserveBank() {
        current_bank_id = bank_pool.ReserveBank(
            [this](std::deque<Bank>& queue, size_t index) { backend.EmplaceBank(queue, index); });
        if (current_bank) {
            current_bank->next_bank = current_bank_id + 1;
        }
        current_bank = &bank_pool.GetBank(current_bank_id);
    }

    size_t ReserveBankSlot() {
        if (!current_bank || current_bank->IsClosed()) {
            ReserveBank();
        }
        auto [built, index] = current_bank->Reserve();
        current_bank_slot = index;
        return index;
    }

    void ReserveHostQuery() {
        size_t new_slot = ReserveBankSlot();
        current_bank->AddReference(1);
        if (current_query) {
            size_t bank_id = current_query->start_bank_id;
            size_t banks_set = current_query->size_banks - 1;
            bool found = bank_id == current_bank_id;
            while (!found && banks_set > 0) {
                Bank& some_bank = bank_pool.GetBank(bank_id);
                bank_id = some_bank.next_bank - 1;
                found = bank_id == current_bank_id;
                banks_set--;
            }
            if (!found) {
                current_query->size_banks++;
            }
            current_query->size_slots++;
        } else {
            current_query_id = BuildQuery();
            current_query = GetQuery(current_query_id);
            current_query->start_bank_id = static_cast<u32>(current_bank_id);
            current_query->size_banks = 1;
            current_query->start_slot = new_slot;
            current_query->size_slots = 1;
        }
    }

    void AbandonCurrentQuery() {
        if (!current_query) {
            return;
        }
        Free(current_query_id);
        current_query = nullptr;
        current_query_id = 0;
    }

    void ShareCurrentSpan(HostQueryBase* query) {
        query->start_bank_id = current_query->start_bank_id;
        query->size_banks = current_query->size_banks;
        query->start_slot = current_query->start_slot;
        query->size_slots = current_query->size_slots;
        ApplyBankOp(query, [](Bank* bank, size_t start, size_t amount) { bank->AddReference(amount); });
    }

    void CarryCurrentQuery() {
        ReplicateCurrentQuery();
        backend.SyncOperation([this] { amend_value = accumulation_value; });
        AbandonCurrentQuery();
    }

    void ReplicateCurrentQuery() {
        if (!current_query) {
            return;
        }
        auto index = BuildQuery();
        auto* new_query = GetQuery(index);
        new_query->guest_address = 0;
        new_query->value = 0;
        new_query->flags &= ~QueryFlagBits::IsOrphan;
        ShareCurrentSpan(new_query);
        pending_flush_queries.push_back(index);
        backend.SyncOperation([this, index] {
            auto* query = GetQuery(index);
            query->value += GetAmendValue();
            SetAccumulationValue(query->value);
            Free(index);
        });
    }

    Backend backend;
    BankPool<Bank> bank_pool;
    std::vector<SyncEvent> pending_sync;
    std::vector<size_t> pending_flush_queries;
    std::deque<std::vector<size_t>> pending_flush_sets;
    std::deque<u64> pending_flush_ticks;
    size_t current_bank_slot{};
    size_t current_bank_id{};
    Bank* current_bank{};
    size_t current_query_id{};
    HostQueryBase* current_query{};
    bool segment_from_zero{true};
    bool accumulation_known_zero{true};
    bool has_started{};
    std::mutex flush_guard;
};

}
