// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <clocale>

#include <QCoreApplication>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

#include "yuzu/input_update_timer.h"

namespace {

void RequirePolling(const EmulationRunning& emulation_running, bool running, int interval_ms) {
    REQUIRE(static_cast<bool>(emulation_running) == running);
    REQUIRE(emulation_running.input_timer.interval() == interval_ms);
    REQUIRE(emulation_running.input_timer.isActive());
    REQUIRE(emulation_running.input_timer.remainingTime() <= interval_ms);
}

}

TEST_CASE("Frontend input polling follows the emulation lifecycle", "[input_update_timer]") {
    int argc = 1;
    char name[] = "tests";
    char* argv[] = {name, nullptr};
    QCoreApplication app{argc, argv};
    std::setlocale(LC_ALL, "C");
    EmulationRunning emulation_running;
    emulation_running.input_timer.start();

    RequirePolling(emulation_running, false, 16);

    emulation_running = true;
    RequirePolling(emulation_running, true, 1);

    emulation_running = false;
    RequirePolling(emulation_running, false, 16);

    emulation_running = true;
    RequirePolling(emulation_running, true, 1);

    emulation_running = false;
    emulation_running = true;
    RequirePolling(emulation_running, true, 1);

    emulation_running = false;
    RequirePolling(emulation_running, false, 16);
}
