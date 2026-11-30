// SPDX-FileCopyrightText: Copyright 2026 Orchid contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/test_seam.h"

#if ORCHID_TEST_SEAMS

#include <mutex>

namespace Core::TestSeam {
namespace {

std::mutex handler_mutex;
std::function<void(const std::string&)> active_handler;

}

void SetHandler(std::function<void(const std::string&)> handler) {
    std::scoped_lock lock{handler_mutex};
    active_handler = std::move(handler);
}

void Reach(const std::string& point) {
    std::function<void(const std::string&)> handler;
    {
        std::scoped_lock lock{handler_mutex};
        handler = active_handler;
    }
    if (handler) {
        handler(point);
    }
}

}

#endif
