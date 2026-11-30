// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/common_funcs.h"
#include "common/common_types.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/vfs/vfs.h"

namespace Core {
class System;
}

namespace FileSys {
class NACP;
class ProgramMetadata;
enum class ContentProviderUnionSlot;
} // namespace FileSys

namespace Kernel {
struct AddressMapping;
class KProcess;
} // namespace Kernel

namespace Loader {

/// File types supported by CTR
enum class FileType {
    Error,
    Unknown,
    NSO,
    NRO,
    NCA,
    NSP,
    NSZ,
    XCI,
    XCZ,
    NAX,
    KIP,
    NUP,
    DeconstructedRomDirectory,
    NX,
};

/**
 * Identifies the type of a supported file/container based on its structure.
 * @param file open file
 * @return FileType of file
 */
FileType IdentifyFile(FileSys::VirtualFile file);

/**
 * Returns whether the file type represents a container format that can bundle multiple titles
 * (currently NSP/XCI).
 */
bool IsContainerType(FileType type);

/**
 * Returns whether a container file is bootable as a game (has Application/Program content).
 *
 * @param file open file
 * @param type optional file type; if Unknown it is auto-detected.
 * @param program_id optional program id hint for multi-program containers.
 * @param program_index optional program index hint for multi-program containers.
 */
bool IsBootableGameContainer(FileSys::VirtualFile file, FileType type = FileType::Unknown,
                             u64 program_id = 0, std::size_t program_index = 0);

/**
 * Guess the type of a bootable file from its name
 * @param name String name of bootable file
 * @return FileType of file. Note: this will return FileType::Unknown if it is unable to determine
 * a filetype, and will never return FileType::Error.
 */
FileType GuessFromFilename(const std::string& name);

/**
 * Convert a FileType into a string which can be displayed to the user.
 */
std::string GetFileTypeString(FileType type);

/// Return type for functions in Loader namespace
enum class ResultStatus : u16 {
    Success,
    ErrorAlreadyLoaded,
    ErrorNotImplemented,
    ErrorNotInitialized,
    ErrorBadNPDMHeader,
    ErrorBadACIDHeader,
    ErrorBadACIHeader,
    ErrorBadFileAccessControl,
    ErrorBadFileAccessHeader,
    ErrorBadKernelCapabilityDescriptors,
    ErrorBadPFSHeader,
    ErrorIncorrectPFSFileSize,
    ErrorBadNCAHeader,
    ErrorMissingProductionKeyFile,
    ErrorMissingHeaderKey,
    ErrorIncorrectHeaderKey,
    ErrorNCA2,
    ErrorNCA0,
    ErrorMissingTitlekey,
    ErrorMissingTitlekek,
    ErrorInvalidRightsID,
    ErrorMissingKeyAreaKey,
    ErrorIncorrectKeyAreaKey,
    ErrorIncorrectTitlekeyOrTitlekek,
    ErrorXCIMissingProgramNCA,
    ErrorNCANotProgram,
    ErrorNoExeFS,
    ErrorBadXCIHeader,
    ErrorXCIMissingPartition,
    ErrorNullFile,
    ErrorMissingNPDM,
    Error32BitISA,
    ErrorUnableToParseKernelMetadata,
    ErrorNoRomFS,
    ErrorIncorrectELFFileSize,
    ErrorLoadingNRO,
    ErrorLoadingNSO,
    ErrorNoIcon,
    ErrorNoControl,
    ErrorBadNAXHeader,
    ErrorIncorrectNAXFileSize,
    ErrorNAXKeyHMACFailed,
    ErrorNAXValidationHMACFailed,
    ErrorNAXKeyDerivationFailed,
    ErrorNAXInconvertibleToNCA,
    ErrorBadNAXFilePath,
    ErrorMissingSDSeed,
    ErrorMissingSDKEKSource,
    ErrorMissingAESKEKGenerationSource,
    ErrorMissingAESKeyGenerationSource,
    ErrorMissingSDSaveKeySource,
    ErrorMissingSDNCAKeySource,
    ErrorNSPMissingProgramNCA,
    ErrorBadBKTRHeader,
    ErrorBKTRSubsectionNotAfterRelocation,
    ErrorBKTRSubsectionNotAtEnd,
    ErrorBadRelocationBlock,
    ErrorBadSubsectionBlock,
    ErrorBadRelocationBuckets,
    ErrorBadSubsectionBuckets,
    ErrorMissingBKTRBaseRomFS,
    ErrorNoPackedUpdate,
    ErrorBadKIPHeader,
    ErrorBLZDecompressionFailed,
    ErrorBadINIHeader,
    ErrorINITooManyKIPs,
    ErrorIntegrityVerificationNotImplemented,
    ErrorIntegrityVerificationFailed,
    ErrorNUPBadFormat,
    ErrorNUPNoBasePackage,
    ErrorSwitch2NcaFormat,
};

std::string GetResultStatusString(ResultStatus status);
std::ostream& operator<<(std::ostream& os, ResultStatus status);

std::string DisplayTitle(std::string_view loader_title,
                         const std::function<std::string()>& installed,
                         const std::function<std::string()>& loose_dump,
                         std::string_view file_name);

/// Interface for loading an application
class AppLoader {
public:
    YUZU_NON_COPYABLE(AppLoader);
    YUZU_NON_MOVEABLE(AppLoader);

    struct LoadParameters {
        s32 main_thread_priority;
        u64 main_thread_stack_size;
    };
    using LoadResult = std::pair<ResultStatus, std::optional<LoadParameters>>;

    explicit AppLoader(FileSys::VirtualFile file_);
    virtual ~AppLoader();
    virtual bool IsSwitch2Program();
    virtual void PrepareForLaunch(Core::System&) {}
    bool UsesExternalUpdate(u32 version) const {
        return used_external_update == version || used_control_update == version;
    }
    std::vector<FileSys::Patch> ReadPatches(const FileSys::PatchManager& patches);
    void UseContainerCatalog(std::vector<FileSys::Patch> catalog);

    /**
     * Returns the type of this file
     *
     * @return FileType corresponding to the loaded file
     */
    virtual FileType GetFileType() const = 0;

    /**
     * Load the application and return the created Process instance
     *
     * @param process The newly created process.
     * @param system  The system that this process is being loaded under.
     *
     * @return The status result of the operation.
     */
    virtual LoadResult Load(Kernel::KProcess& process, Core::System& system) = 0;

    /**
     * Try to verify the integrity of the file.
     */
    virtual ResultStatus VerifyIntegrity(std::function<bool(size_t, size_t)> progress_callback) {
        return ResultStatus::ErrorIntegrityVerificationNotImplemented;
    }

    /**
     * Get the code (typically .code section) of the application
     *
     * @param[out] buffer Reference to buffer to store data
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadCode(std::vector<u8>& buffer) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the icon (typically icon section) of the application
     *
     * @param[out] buffer Reference to buffer to store data
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadIcon(std::vector<u8>& buffer) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the banner (typically banner section) of the application
     * In the context of NX, this is the animation that displays in the bottom right of the screen
     * when a game boots. Stored in GIF format.
     *
     * @param[out] buffer Reference to buffer to store data
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadBanner(std::vector<u8>& buffer) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the logo (typically logo section) of the application
     * In the context of NX, this is the static image that displays in the top left of the screen
     * when a game boots. Stored in JPEG format.
     *
     * @param[out] buffer Reference to buffer to store data
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadLogo(std::vector<u8>& buffer) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the program id of the application
     *
     * @param[out] out_program_id Reference to store program id into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadProgramId(u64& out_program_id) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the program ids of the application
     *
     * @param[out] out_program_ids Reference to store program ids into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadProgramIds(std::vector<u64>& out_program_ids) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the RomFS of the application
     * Since the RomFS can be huge, we return a file reference instead of copying to a buffer
     *
     * @param[out] out_file The directory containing the RomFS
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadRomFS(FileSys::VirtualFile& out_file) {
        return ResultStatus::ErrorNotImplemented;
    }

    /// Informational content embedded in this container; never mounts payloads.
    virtual std::vector<FileSys::Patch> ReadEmbeddedPatches() const {
        return {};
    }

    /**
     * Get the raw update of the application, should it come packed with one
     *
     * @param[out] out_file The raw update NCA file (Program-type)
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadUpdateRaw(FileSys::VirtualFile& out_file) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get whether or not updates can be applied to the RomFS.
     * By default, this is true, however for formats where it cannot be guaranteed that the RomFS is
     * the base game it should be set to false.
     *
     * @return bool indicating whether or not the RomFS is updatable.
     */
    virtual bool IsRomFSUpdatable() const {
        return true;
    }

    /**
     * Get the title of the application
     *
     * @param[out] title Reference to store the application title into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadTitle(std::string& title) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the control data (CNMT) of the application
     *
     * @param[out] control Reference to store the application control data into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadControlData(FileSys::NACP& control) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the program metadata (main.npdm) of the title
     *
     * @param[out] out Reference to store the program metadata into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadProgramMetadata(FileSys::ProgramMetadata& out) {
        return ResultStatus::ErrorNotImplemented;
    }

    /**
     * Get the application's display version ("1.8.0"), from its control data by default
     *
     * @param[out] version Reference to store the display version into
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadDisplayVersion(std::string& version);

    /**
     * Get the RomFS of the manual of the application
     *
     * @param[out] out_file The raw manual RomFS of the game
     *
     * @return ResultStatus result of function
     */
    virtual ResultStatus ReadManualRomFS(FileSys::VirtualFile& out_file) {
        return ResultStatus::ErrorNotImplemented;
    }

    using Modules = std::map<VAddr, std::string>;

    virtual ResultStatus ReadNSOModules(Modules& modules) {
        return ResultStatus::ErrorNotImplemented;
    }

    const FileSys::VirtualFile& GetFile() const {
        return file;
    }

protected:
    FileSys::VirtualFile file;
    bool is_loaded = false;
    void PrepareChild(AppLoader& child, Core::System& system);
    std::optional<u32> used_external_update;
    std::optional<u32> used_control_update;
    std::optional<u32> required_external_update;

private:
    std::vector<FileSys::Patch> container_catalog;
};

/**
 * Identifies a bootable file and return a suitable loader
 *
 * @param system The system context.
 * @param file   The bootable file.
 * @param program_index Specifies the index within the container of the program to launch.
 *
 * @return the best loader for this file.
 */
std::unique_ptr<AppLoader> GetLoader(Core::System& system, FileSys::VirtualFile file,
                                     u64 program_id = 0, std::size_t program_index = 0,
                                     std::optional<std::size_t> switched_index = std::nullopt,
                                     u64 target_program_id = 0);

struct LaunchCatalog {
    u32 version;
    std::optional<FileSys::ContentProviderUnionSlot> base_slot;
    std::optional<FileSys::ContentProviderUnionSlot> update_slot;

    static LaunchCatalog Read(Core::System& system, u64 id);
};

struct ProgramLaunch {
    FileSys::VirtualFile launch_file;
    std::unique_ptr<AppLoader> loader;
    u64 id{};
    bool switch2{};
    std::vector<FileSys::Patch> patches;
    LaunchCatalog catalog;
    std::string MissingRequiredPackage() const;
};

std::shared_ptr<ProgramLaunch> PrepareProgramLaunch(Core::System& system, FileSys::VirtualFile file,
                                                    u64 running_id, std::size_t index,
                                                    std::optional<u64> requested_id);

std::unique_ptr<AppLoader> ResolveProgramTarget(Core::System& system, FileSys::VirtualFile file,
                                                u64 running_id, std::size_t index,
                                                std::optional<u64> requested_id);

/**
 * The RomFS to dump for a file that is never installed. A NUP has no installed NCA to patch; its
 * loader already merges the base, the enabled update and the edition RomFS.
 *
 * @return std::nullopt for other files, whose RomFS comes from the installed content; otherwise
 * the loader's merged RomFS, or nullptr if the NUP's RomFS cannot be read.
 */
std::optional<FileSys::VirtualFile> ReadUninstalledRomFS(AppLoader& loader);

} // namespace Loader
