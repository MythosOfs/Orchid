// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QTimer>

inline void SetInputUpdateInterval(QTimer& timer, bool emulation_running) {
    timer.setInterval(emulation_running ? 1 : 16);
}
