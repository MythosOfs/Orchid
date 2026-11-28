// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/common_types.h"
#include "core/loader/loader.h"

namespace Core {
class System;
}

namespace FileSys {
class ContentProvider;
class NACP;
class NCA;
class ProgramMetadata;
}

namespace Loader {

class AppLoader_DeconstructedRomDirectory;

/// Loads an NCA file
class AppLoader_NCA final : public AppLoader {
public:
    explicit AppLoader_NCA(FileSys::VirtualFile file_, u64 update_only_program_id = 0,
                           std::optional<u32> version = {}, FileSys::VirtualFile packed = {});
    ~AppLoader_NCA() override;

    /**
     * Identifies whether or not the given file is an NCA file.
     *
     * @param nca_file The file to identify.
     *
     * @return FileType::NCA, or FileType::Error if the file is not an NCA file.
     */
    static FileType IdentifyType(const FileSys::VirtualFile& nca_file);

    FileType GetFileType() const override {
        return IdentifyType(file);
    }

    LoadResult Load(Kernel::KProcess& process, Core::System& system) override;

    ResultStatus VerifyIntegrity(std::function<bool(size_t, size_t)> progress_callback) override;

    ResultStatus ReadRomFS(FileSys::VirtualFile& dir) override;
    ResultStatus ReadProgramId(u64& out_program_id) override;
    ResultStatus ReadControlData(FileSys::NACP& out_control) override;
    ResultStatus ReadProgramMetadata(FileSys::ProgramMetadata& out) override;
    ResultStatus ReadTitle(std::string& out_title) override;

    ResultStatus ReadBanner(std::vector<u8>& buffer) override;
    ResultStatus ReadLogo(std::vector<u8>& buffer) override;

    ResultStatus ReadNSOModules(Modules& modules) override;

    bool IsRomFSUpdatable() const override {
        return !prepared;
    }
    u64 GetProgramId() const;
    bool MatchesPackageId(u64 id) const;
    void PrepareForLaunch(Core::System& system) override;

private:
    std::unique_ptr<FileSys::NCA> nca;
    u64 update_only_program_id{};
    bool prepared{};
    u64 executable_id{};
    FileSys::VirtualDir program_exefs;
    FileSys::VirtualFile program_romfs;
    FileSys::VirtualFile packed_update;
    std::unique_ptr<FileSys::NACP> nacp;
    std::unique_ptr<AppLoader_DeconstructedRomDirectory> directory_loader;
};

} // namespace Loader
