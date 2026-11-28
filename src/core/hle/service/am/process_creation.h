// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "common/common_types.h"
#include "core/file_sys/vfs/vfs_types.h"

namespace FileSys {
enum class ContentProviderUnionSlot;
}

namespace Core {
class System;
}

namespace Loader {
class AppLoader;
struct LaunchCatalog;
enum class ResultStatus : u16;
} // namespace Loader

namespace Service {
class Process;
}

namespace Service::AM {

std::unique_ptr<Process> CreateProcess(Core::System& system, u64 program_id, u8 minimum_key_generation, u8 maximum_key_generation);
std::unique_ptr<Process> CreateApplicationProcess(
    std::vector<u8>& out_control, std::unique_ptr<Loader::AppLoader>& out_loader,
    Loader::ResultStatus& out_load_result, Core::System& system, FileSys::VirtualFile file,
    u64 program_id, u64 program_index,
    std::optional<FileSys::ContentProviderUnionSlot> base_slot = std::nullopt,
    bool use_discovered_content = false, std::optional<std::size_t> switched_index = std::nullopt,
    u64 target_program_id = 0);

std::unique_ptr<Process> CreateResolvedApplicationProcess(
    std::vector<u8>& out_control, std::unique_ptr<Loader::AppLoader>& out_loader,
    Loader::ResultStatus& out_load_result, Core::System& system,
    std::optional<FileSys::ContentProviderUnionSlot> base_slot = std::nullopt,
    bool use_discovered_content = false, const Loader::LaunchCatalog* prepared_catalog = nullptr);

bool ReinitializeProcess(Core::System& system, Process& process, u64 program_id);

} // namespace Service::AM
