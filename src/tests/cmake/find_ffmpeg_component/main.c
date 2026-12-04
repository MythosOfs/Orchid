// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>

int main(void) {
    return avcodec_version() == 0 || avutil_version() == 0;
}
