// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utility>

#include "common/common_types.h"

namespace Common {

class SessionCounter {
public:
    u64 Current() const {
        return current;
    }

    bool IsCurrent(u64 session) const {
        return session == current;
    }

    bool Accepts(u64 session) const {
        return IsCurrent(session) && !shutting_down;
    }

    template <typename Action>
    auto Bind(Action action) const {
        return [this, source = current, action = std::move(action)](auto&&... args) {
            if (Accepts(source)) {
                action(std::forward<decltype(args)>(args)...);
            }
        };
    }

    template <typename Confirm, typename Action>
    void RunIfConfirmed(Confirm&& confirm, Action action) const {
        const auto bound = Bind(std::move(action));
        if (confirm()) {
            bound();
        }
    }

    bool ReturnsToHomeMenu() const {
        return returns_to_home_menu;
    }

    void SetReturnsToHomeMenu(bool returns) {
        returns_to_home_menu = returns;
    }

    void BeginShutdown() {
        shutting_down = true;
    }

    void Claim() {
        ++current;
    }

    void End() {
        ++current;
        shutting_down = false;
        returns_to_home_menu = false;
    }

    template <typename Shutdown, typename Boot>
    void Replace(Shutdown&& shutdown, Boot&& boot) {
        const u64 outgoing = current;
        const bool destination = returns_to_home_menu;
        shutdown();
        if (current != outgoing + 1) {
            return;
        }
        returns_to_home_menu = destination;
        boot();
    }

private:
    u64 current = 0;
    bool shutting_down = false;
    bool returns_to_home_menu = false;
};

} // namespace Common
