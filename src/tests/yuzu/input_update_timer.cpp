// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <QCoreApplication>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

#include "yuzu/input_update_timer.h"

TEST_CASE("Frontend input polling follows the emulation lifecycle", "[input_update_timer]") {
    int argc = 1;
    char name[] = "tests";
    char* argv[] = {name, nullptr};
    QCoreApplication app{argc, argv};
    QTimer timer;

    SetInputUpdateInterval(timer, false);
    timer.start();
    REQUIRE(timer.interval() == 16);
    REQUIRE(timer.isActive());

    SetInputUpdateInterval(timer, true);
    REQUIRE(timer.interval() == 1);
    REQUIRE(timer.isActive());

    SetInputUpdateInterval(timer, false);
    REQUIRE(timer.interval() == 16);
    REQUIRE(timer.isActive());
}
