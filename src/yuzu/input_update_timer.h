// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QTimer>

class EmulationRunning {
public:
    EmulationRunning() {
        input_timer.setInterval(16);
    }

    EmulationRunning& operator=(bool running) {
        value = running;
        input_timer.setInterval(running ? 1 : 16);
        return *this;
    }

    operator bool() const {
        return value;
    }

    QTimer input_timer;

private:
    bool value = false;
};
