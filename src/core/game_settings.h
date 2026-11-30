// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace VideoCore { class RendererBase; }

namespace Core::GameSettings {

enum class OS {
    Windows,
    Linux,
    MacOS,
    IOS,
    Android,
    FireOS,
    HarmonyOS,
    FreeBSD,
    DragonFlyBSD,
    NetBSD,
    OpenBSD,
    HaikuOS,
    AIX,
    Managarm,
    RedoxOS,
    Solaris,
    Unknown,
};

enum class GPUVendor {
    Nvidia,
    AMD,
    Intel,
    Apple,
    Qualcomm,
    ARM,
    Imagination,
    Microsoft,
    Unknown,
};

enum class TitleID : std::uint64_t {
    NinjaGaidenRagebound = 0x0100781020710000ULL,
    Orbitals = 0x040004F027560000ULL,
    MarioTennisFever = 0x0400D4201C6EA000ULL,
    HyruleWarriorsAgeOfImprisonment = 0x04003F40232DE000ULL,
    DonkeyKongBananza = 0x040074A01BF12000ULL,
    StarFox = 0x0400E88025B1A000ULL,
    YoshiMysteriousBook = 0x0400245021D2C000ULL,
    XenobladeChroniclesDENintendoSwitch2Edition = 0x0400FF500E34A001ULL,
    SuperMarioBrosWonderNintendoSwitch2Edition = 0x040015100B514001ULL,
    KirbyForgottenLandNintendoSwitch2Edition = 0x04004D300C5AE001ULL,
    PokemonPokopia = 0x0400A3A01EE4C000ULL,
};

struct EnvironmentInfo {
    OS os{OS::Unknown};
    GPUVendor vendor{GPUVendor::Unknown};
    std::string vendor_string; // raw string from driver
};

EnvironmentInfo DetectEnvironment(const VideoCore::RendererBase& renderer);

void LoadOverrides(std::uint64_t program_id, const VideoCore::RendererBase& renderer);

/// Title defaults for settings read while the renderer is created, applied before that (no
/// renderer to look at yet). Same rule as LoadOverrides: only where the user kept the global value.
void LoadEarlyOverrides(std::uint64_t program_id);

} // namespace Core::GameSettings
