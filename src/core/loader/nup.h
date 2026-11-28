// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <optional>
#include <string>

#include "core/file_sys/nup_container.h"
#include "core/loader/loader.h"

union Result;

namespace FileSys {
class NACP;
class NupContainer;
} // namespace FileSys

namespace Loader {

struct NupBootProgram {
    std::vector<bool> eligible;
    std::optional<std::size_t> control_source;
    std::optional<std::size_t> edition_data_source;
    std::optional<std::size_t> program_index;
    std::optional<std::size_t> update_index;
    std::optional<std::size_t> base_index;
    std::optional<std::size_t> data_update_index;
    std::optional<std::size_t> local_data_index;
    std::optional<std::size_t> code_package;
    u64 program_id{};
    FileSys::VirtualFile control;
    FileSys::VirtualDir edition_overlay;
    FileSys::VirtualDir exefs;
    bool edition_program{};
    FileSys::VirtualDir edition_romfs;
    bool switch1_program{};
    bool base_romfs_only{};
};

NupBootProgram SelectNupBootProgram(FileSys::NupContainer& nup,
                                    std::optional<std::size_t> switched_index,
                                    u64 target_program_id = 0);

/// Loads a NUP (NX Package) container: loose ExeFS/RomFS trees for a base
/// program plus its updates in one file. The newest update package is layered
/// over the base; add-on content RomFS trees are registered with the DLC service.
class AppLoader_NUP final : public AppLoader {
public:
    explicit AppLoader_NUP(FileSys::VirtualFile file_,
                           std::optional<std::size_t> switched_index = std::nullopt,
                           u64 target_program_id = 0);
    ~AppLoader_NUP() override;

    Result RegisterProcessRomFS(Core::System& system, u64 process_id);

    /**
     * Identifies whether or not the given file is a NUP container.
     *
     * @param nup_file The file to identify.
     *
     * @return FileType::NUP, or FileType::Error if the file is not a NUP.
     */
    static FileType IdentifyType(const FileSys::VirtualFile& nup_file);

    FileType GetFileType() const override {
        return FileType::NUP;
    }

    void PrepareForLaunch(Core::System& system) override;
    LoadResult Load(Kernel::KProcess& process, Core::System& system) override;

    ResultStatus VerifyIntegrity(std::function<bool(size_t, size_t)> progress_callback) override;

    std::vector<FileSys::Patch> ReadEmbeddedPatches() const override;

    ResultStatus ReadRomFS(FileSys::VirtualFile& out_file) override;
    bool IsRomFSUpdatable() const override;
    ResultStatus ReadProgramId(u64& out_program_id) override;
    ResultStatus ReadProgramIds(std::vector<u64>& out_program_ids) override;
    ResultStatus ReadProgramMetadata(FileSys::ProgramMetadata& out) override;
    ResultStatus ReadIcon(std::vector<u8>& buffer) override;
    ResultStatus ReadTitle(std::string& title) override;
    ResultStatus ReadDisplayVersion(std::string& version) override;
    ResultStatus ReadControlData(FileSys::NACP& control) override;
    ResultStatus ReadNSOModules(Modules& modules) override;

private:
    FileSys::VirtualDir MergedLegacyRomFS();

    std::unique_ptr<FileSys::NupContainer> nup;
    std::unique_ptr<AppLoader> secondary_loader;
    /// The update layered over the base: the newest one not switched off in the Add-Ons tab.
    std::optional<std::size_t> update_index;
    std::optional<std::size_t> base_index;
    std::optional<std::size_t> data_update_index;
    std::optional<std::size_t> local_data_index;
    FileSys::VirtualDir edition_romfs;
    std::vector<bool> used_packages;
    std::vector<bool> eligible_updates;
    std::optional<std::size_t> executable_package;
    bool base_romfs_only{};

    std::unique_ptr<FileSys::NACP> nacp_file;
    FileSys::VirtualFile icon_file;
    FileSys::VirtualDir legacy_edition_overlay;
    u64 base_title_id{};
    std::string display_version;
    std::string title_override;
    bool has_program{};
};

} // namespace Loader
