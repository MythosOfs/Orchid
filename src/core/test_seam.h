// SPDX-FileCopyrightText: Copyright 2026 Orchid contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "core/test_seam_config.h"

#if ORCHID_TEST_SEAMS

#include <functional>
#include <string>

namespace Core::TestSeam {

void SetHandler(std::function<void(const std::string&)> handler);
void Reach(const std::string& point);

}

#define ORCHID_TEST_SEAM(point) ::Core::TestSeam::Reach(point)

#else

#define ORCHID_TEST_SEAM(point) static_cast<void>(sizeof(point))

#endif
