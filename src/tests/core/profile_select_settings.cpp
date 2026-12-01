// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/am/frontend/applet_profile_select.h"

using namespace Service::AM::Frontend;

namespace {

std::vector<u8> Filled(std::size_t size) {
    return std::vector<u8>(size, 0x01);
}

bool IsZero(const UiSettingsDisplayOptions& options) {
    constexpr std::array<u8, sizeof(UiSettingsDisplayOptions)> zero{};
    return std::memcmp(&options, zero.data(), zero.size()) == 0;
}

}

TEST_CASE("Profile select empty storage yields the default settings", "[profile_select]") {
    const UiSettings settings = ReadUiSettings<UiSettings>(std::span<const u8>{});
    CHECK(settings.mode == UiMode::UserSelector);
    CHECK(settings.invalid_uid_list == decltype(settings.invalid_uid_list){});
    CHECK(settings.application_id == 0);
    CHECK(IsZero(settings.display_options));
    CHECK(settings.purpose == UserSelectionPurpose::General);
}

TEST_CASE("Profile select short storage leaves the missing fields at zero", "[profile_select]") {
    const auto storage = Filled(sizeof(UiSettings));
    UiSettings settings = ReadUiSettings<UiSettings>(storage);
    REQUIRE_FALSE(IsZero(settings.display_options));
    settings =
        ReadUiSettings<UiSettings>(std::span(storage).first(offsetof(UiSettings, display_options)));
    CHECK(settings.mode == UiMode{0x01010101});
    CHECK(settings.application_id == 0x0101010101010101ULL);
    CHECK(IsZero(settings.display_options));
    CHECK(settings.purpose == UserSelectionPurpose::General);
}

TEST_CASE("Profile select copies exactly the bytes of every prefix", "[profile_select]") {
    const auto storage = Filled(sizeof(UiSettings));
    for (std::size_t length = 1; length <= sizeof(UiSettings); ++length) {
        const UiSettings settings = ReadUiSettings<UiSettings>(std::span(storage).first(length));
        std::array<u8, sizeof(UiSettings)> bytes{};
        std::memcpy(bytes.data(), &settings, bytes.size());
        std::array<u8, sizeof(UiSettings)> expected{};
        std::fill_n(expected.begin(), length, u8{0x01});
        CAPTURE(length);
        CHECK(bytes == expected);
    }
}

TEST_CASE("Profile select exact storage fills every field", "[profile_select]") {
    const auto storage = Filled(sizeof(UiSettings));
    const UiSettings settings = ReadUiSettings<UiSettings>(storage);
    CHECK(settings.display_options.show_user_selector);
    CHECK(settings.purpose == UserSelectionPurpose{0x01010101});
}

TEST_CASE("Profile select oversized storage reads only the settings size", "[profile_select]") {
    auto storage = Filled(sizeof(UiSettingsV1));
    storage.resize(sizeof(UiSettingsV1) + 16, 0xff);
    const UiSettingsV1 settings = ReadUiSettings<UiSettingsV1>(storage);
    CHECK(settings.mode == UiMode{0x01010101});
    CHECK(settings.display_options.is_unqualified_user_selectable);
    CHECK(reinterpret_cast<const u8*>(&settings)[sizeof(UiSettingsV1) - 1] == 0x01);
}
