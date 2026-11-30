// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <concepts>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include "common/concepts.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/file_sys/card_image.h"
#include "core/file_sys/common_funcs.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/submission_package.h"
#include "core/hle/kernel/k_process.h"
#include "core/loader/deconstructed_rom_directory.h"
#include "core/loader/kip.h"
#include "core/loader/nax.h"
#include "core/loader/nca.h"
#include "core/loader/nro.h"
#include "core/loader/nso.h"
#include "core/loader/nsp.h"
#include "core/loader/nup.h"
#include "core/loader/nx.h"
#include "core/loader/xci.h"

namespace Loader {

namespace {

template <std::derived_from<AppLoader> T>
std::optional<FileType> IdentifyFileLoader(FileSys::VirtualFile file) {
    const auto file_type = T::IdentifyType(file);
    if (file_type != FileType::Error) {
        return file_type;
    }
    return std::nullopt;
}

struct IndexedProgram {
    FileSys::VirtualFile file;
    u64 program_id;
    bool update_only;
    std::optional<u32> version;
};

std::optional<IndexedProgram> ResolveIndexedProgram(Core::System& system, u64 target_id,
                                                    std::size_t program_index) {
    if (target_id == 0) {
        return std::nullopt;
    }

    const auto& provider = system.GetContentProvider();

    if (auto base = provider.GetEntryRaw(target_id, FileSys::ContentRecordType::Program)) {
        LOG_INFO(Loader, "Program index {} resolved to {:016X}", program_index, target_id);
        return IndexedProgram{std::move(base), target_id, false, {}};
    }

    const auto update_id = FileSys::GetUpdateTitleID(target_id);
    FileSys::PatchManager patches{target_id, system.GetFileSystemController(), provider};
    auto update = patches.SelectUpdate(FileSys::ContentRecordType::Program);
    if (update.file) {
        LOG_INFO(Loader, "Program index {} has no base program, loading it from update {:016X}",
                 program_index, update_id);
        return IndexedProgram{std::move(update.file), target_id, true, update.version};
    }

    LOG_WARNING(Loader, "No program NCA for {:016X} (index {}), falling back to the container",
                target_id, program_index);
    return std::nullopt;
}

std::shared_ptr<FileSys::NSP> OpenContainerAsNsp(FileSys::VirtualFile file, FileType type,
                                                 u64 program_id = 0,
                                                 std::size_t program_index = 0) {
    if (!file) {
        return nullptr;
    }

    if (type == FileType::NSP || type == FileType::NSZ) {
        auto nsp = std::make_shared<FileSys::NSP>(file, program_id, program_index);
        return nsp->GetStatus() == ResultStatus::Success ? nsp : nullptr;
    }

    if (type == FileType::XCI || type == FileType::XCZ) {
        FileSys::XCI xci{file, program_id, program_index};
        if (xci.GetStatus() == ResultStatus::Success) {
            auto secure_nsp = xci.GetSecurePartitionNSP();
            if (secure_nsp != nullptr && secure_nsp->GetStatus() == ResultStatus::Success) {
                return secure_nsp;
            }
        }

        // PFS0-shaped .xcz (NSZ-style container) does not parse as XCI; fall back to NSP.
        if (type == FileType::XCZ) {
            auto nsp = std::make_shared<FileSys::NSP>(file, program_id, program_index);
            return nsp->GetStatus() == ResultStatus::Success ? nsp : nullptr;
        }

        return nullptr;
    }

    return nullptr;
}

bool HasApplicationProgramContent(const std::shared_ptr<FileSys::NSP>& nsp) {
    if (!nsp) {
        return false;
    }

    const auto& ncas = nsp->GetNCAs();
    return std::any_of(ncas.cbegin(), ncas.cend(), [](const auto& title_entry) {
        const auto& nca_map = title_entry.second;
        return nca_map.find(
                   {FileSys::TitleType::Application, FileSys::ContentRecordType::Program}) !=
               nca_map.end();
    });
}

} // namespace

FileType IdentifyFile(FileSys::VirtualFile file) {
    if (const auto nsp_type = IdentifyFileLoader<AppLoader_NSP>(file)) {
        return *nsp_type;
    } else if (const auto xci_type = IdentifyFileLoader<AppLoader_XCI>(file)) {
        return *xci_type;
    } else if (const auto nup_type = IdentifyFileLoader<AppLoader_NUP>(file)) {
        return *nup_type;
    } else if (const auto nx_type = IdentifyFileLoader<AppLoader_NX>(file)) {
        return *nx_type;
    } else if (const auto nro_type = IdentifyFileLoader<AppLoader_NRO>(file)) {
        return *nro_type;
    } else if (const auto nca_type = IdentifyFileLoader<AppLoader_NCA>(file)) {
        return *nca_type;
    } else if (const auto nax_type = IdentifyFileLoader<AppLoader_NAX>(file)) {
        return *nax_type;
    } else if (const auto kip_type = IdentifyFileLoader<AppLoader_KIP>(file)) {
        return *kip_type;
    } else if (const auto nso_type = IdentifyFileLoader<AppLoader_NSO>(file)) {
        return *nso_type;
    } else if (const auto romdir_type =
                   IdentifyFileLoader<AppLoader_DeconstructedRomDirectory>(file)) {
        return *romdir_type;
    } else {
        return FileType::Unknown;
    }
}

bool IsContainerType(FileType type) {
    return type == FileType::NSP || type == FileType::NSZ || type == FileType::XCI ||
           type == FileType::XCZ || type == FileType::NUP || type == FileType::NX;
}

bool IsBootableGameContainer(FileSys::VirtualFile file, FileType type, u64 program_id,
                             std::size_t program_index) {
    if (!file) {
        return false;
    }

    if (type == FileType::Unknown) {
        type = IdentifyFile(file);
    }

    if (type == FileType::NUP) {
        FileSys::NupContainer nup{file};
        if (nup.GetStatus() != ResultStatus::Success) {
            return false;
        }
        const auto boot = SelectNupBootProgram(nup, std::nullopt);
        return boot.exefs && boot.exefs->GetFile("main") && boot.exefs->GetFile("main.npdm");
    }

    if (type == FileType::NX) {
        return AppLoader_NX::IsBootable(file);
    }

    if (!IsContainerType(type)) {
        return false;
    }

    return HasApplicationProgramContent(OpenContainerAsNsp(file, type, program_id, program_index));
}

FileType GuessFromFilename(const std::string& name) {
    if (name == "main")
        return FileType::DeconstructedRomDirectory;
    else if (name == "00")
        return FileType::NCA;

    auto const extension =
        Common::ToLower(std::string(Common::FS::GetExtensionFromFilename(name)));
    if (extension == "nro")
        return FileType::NRO;
    else if (extension == "nso")
        return FileType::NSO;
    else if (extension == "nca")
        return FileType::NCA;
    else if (extension == "xci")
        return FileType::XCI;
    else if (extension == "xcz")
        return FileType::XCZ;
    else if (extension == "nsp")
        return FileType::NSP;
    else if (extension == "nup")
        return FileType::NUP;
    else if (extension == "nx")
        return FileType::NX;
    else if (extension == "nsz")
        return FileType::NSZ;
    else if (extension == "kip")
        return FileType::KIP;
    return FileType::Unknown;
}

std::string GetFileTypeString(FileType type) {
    switch (type) {
    case FileType::NRO:
        return "NRO";
    case FileType::NSO:
        return "NSO";
    case FileType::NCA:
        return "NCA";
    case FileType::XCI:
        return "XCI";
    case FileType::XCZ:
        return "XCZ";
    case FileType::NAX:
        return "NAX";
    case FileType::NSP:
        return "NSP";
    case FileType::NSZ:
        return "NSZ";
    case FileType::NUP:
        return "NUP";
    case FileType::NX:
        return "NX";
    case FileType::KIP:
        return "KIP";
    case FileType::DeconstructedRomDirectory:
        return "Directory";
    case FileType::Error:
    case FileType::Unknown:
        break;
    }

    return "unknown";
}

constexpr std::array<const char*, 71> RESULT_MESSAGES{
    "The operation completed successfully.",
    "The loader requested to load is already loaded.",
    "The operation is not implemented.",
    "The loader is not initialized properly.",
    "The NPDM file has a bad header.",
    "The NPDM has a bad ACID header.",
    "The NPDM has a bad ACI header,",
    "The NPDM file has a bad file access control.",
    "The NPDM has a bad file access header.",
    "The NPDM has bad kernel capability descriptors.",
    "The PFS/HFS partition has a bad header.",
    "The PFS/HFS partition has incorrect size as determined by the header.",
    "The NCA file has a bad header.",
    "The general keyfile could not be found.",
    "The NCA header could not be read: the header key (header_key) is missing from your keys, "
    "or the file is damaged.",
    "The NCA Header key is incorrect or the header is invalid.",
    "Support for NCA2-type NCAs is not implemented.",
    "Support for NCA0-type NCAs is not implemented.",
    "The title key for this game is missing. Add it to title.keys, or use a dump that includes "
    "its ticket.",
    "The titlekek for this game's key generation is missing from prod.keys.",
    "The Rights ID in the header is invalid.",
    "The key area key for this game's key generation is missing from prod.keys.",
    "The key area key is incorrect or the section header is invalid.",
    "The titlekey and/or titlekek is incorrect or the section header is invalid.",
    "The XCI file is missing a Program-type NCA.",
    "The NCA file is not an application.",
    "The Program-type NCA contains no executable. An update may be required.",
    "The XCI file has a bad header.",
    "The XCI file is missing a partition.",
    "The file could not be found or does not exist.",
    "The game is missing a program metadata file (main.npdm).",
    "The game uses the currently-unimplemented 32-bit architecture.",
    "Unable to completely parse the kernel metadata when loading the emulated process",
    "The RomFS could not be found.",
    "The ELF file has incorrect size as determined by the header.",
    "There was a general error loading the NRO into emulated memory.",
    "There was a general error loading the NSO into emulated memory.",
    "There is no icon available.",
    "There is no control data available.",
    "The NAX file has a bad header.",
    "The NAX file has incorrect size as determined by the header.",
    "The HMAC to generated the NAX decryption keys failed.",
    "The HMAC to validate the NAX decryption keys failed.",
    "The NAX key derivation failed.",
    "The NAX file cannot be interpreted as an NCA file.",
    "The NAX file has an incorrect path.",
    "The SD seed could not be found or derived.",
    "The SD KEK Source could not be found.",
    "The AES KEK Generation Source could not be found.",
    "The AES Key Generation Source could not be found.",
    "The SD Save Key Source could not be found.",
    "The SD NCA Key Source could not be found.",
    "The NSP file is missing a Program-type NCA.",
    "The BKTR-type NCA has a bad BKTR header.",
    "The BKTR Subsection entry is not located immediately after the Relocation entry.",
    "The BKTR Subsection entry is not at the end of the media block.",
    "The BKTR-type NCA has a bad Relocation block.",
    "The BKTR-type NCA has a bad Subsection block.",
    "The BKTR-type NCA has a bad Relocation bucket.",
    "The BKTR-type NCA has a bad Subsection bucket.",
    "Game updates cannot be loaded directly. Load the base game instead.",
    "The NSP or XCI does not contain an update in addition to the base game.",
    "The KIP file has a bad header.",
    "The KIP BLZ decompression of the section failed unexpectedly.",
    "The INI file has a bad header.",
    "The INI file contains more than the maximum allowable number of KIP files.",
    "Integrity verification could not be performed for this file.",
    "Integrity verification failed.",
    "The NUP container is malformed or its TOC hash does not match.",
    "The NUP container does not contain a loadable base package.",
    "The NCA uses the Switch 2 format (NHR0), which is not supported yet, with or without keys.",
};

std::string DisplayTitle(std::string_view loader_title,
                         const std::function<std::string()>& installed,
                         const std::function<std::string()>& loose_dump,
                         std::string_view file_name) {
    const auto usable = [](std::string_view name) { return !name.empty() && name != " "; };
    if (usable(loader_title)) {
        return std::string{loader_title};
    }
    for (const auto* fallback : {&installed, &loose_dump}) {
        if (std::string name = (*fallback)(); usable(name)) {
            return name;
        }
    }
    return std::string{file_name};
}

std::string GetResultStatusString(ResultStatus status) {
    return RESULT_MESSAGES.at(static_cast<std::size_t>(status));
}

std::ostream& operator<<(std::ostream& os, ResultStatus status) {
    os << RESULT_MESSAGES.at(static_cast<std::size_t>(status));
    return os;
}

AppLoader::AppLoader(FileSys::VirtualFile file_) : file(std::move(file_)) {}
AppLoader::~AppLoader() = default;

bool AppLoader::IsSwitch2Program() {
    FileSys::ProgramMetadata metadata;
    return ReadProgramMetadata(metadata) == ResultStatus::Success && metadata.IsSwitch2();
}

std::vector<FileSys::Patch> AppLoader::ReadPatches(const FileSys::PatchManager& patches) {
    FileSys::VirtualFile update;
    ReadUpdateRaw(update);
    auto rows = patches.GetPatches(
        std::move(update), container_catalog.empty() ? ReadEmbeddedPatches() : container_catalog);
    for (auto& row : rows) {
        if (row.source == FileSys::PatchSource::External &&
            row.type == FileSys::PatchType::Update) {
            row.enabled = UsesExternalUpdate(row.numeric_version);
            row.required_for_start = required_external_update == row.numeric_version;
        }
    }
    return rows;
}

void AppLoader::PrepareChild(AppLoader& child, Core::System& system) {
    child.PrepareForLaunch(system);
    used_external_update = child.used_external_update;
    required_external_update = child.required_external_update;
}

void AppLoader::UseContainerCatalog(std::vector<FileSys::Patch> catalog) {
    for (auto& row : catalog)
        row.enabled = false;
    required_external_update.reset();
    container_catalog = std::move(catalog);
}

ResultStatus AppLoader::ReadDisplayVersion(std::string& version) {
    FileSys::NACP control;
    if (const ResultStatus result = ReadControlData(control); result != ResultStatus::Success) {
        return result;
    }
    version = control.GetVersionString();
    return ResultStatus::Success;
}

/**
 * Get a loader for a file with a specific type
 * @param system The system context to use.
 * @param file   The file to retrieve the loader for
 * @param type   The file type
 * @param program_index Specifies the index within the container of the program to launch.
 * @return std::unique_ptr<AppLoader> a pointer to a loader object;  nullptr for unsupported type
 */
static std::unique_ptr<AppLoader> GetFileLoader(Core::System& system, FileSys::VirtualFile file,
                                                FileType type, u64 program_id,
                                                std::size_t program_index,
                                                std::optional<std::size_t> switched_index,
                                                u64 target_program_id) {
    switch (type) {
    // NX NSO file format.
    case FileType::NSO:
        return std::make_unique<AppLoader_NSO>(std::move(file));

    // NX NRO file format.
    case FileType::NRO:
        return std::make_unique<AppLoader_NRO>(std::move(file));

    // NX NCA (Nintendo Content Archive) file format.
    case FileType::NCA:
        return std::make_unique<AppLoader_NCA>(std::move(file));

    // NX XCI (nX Card Image) file format.
    case FileType::XCI:
        return std::make_unique<AppLoader_XCI>(std::move(file), system.GetFileSystemController(),
                                               system.GetContentProvider(), program_id,
                                               program_index);

    // NCZ-compressed XCI container. XCI-shaped .xcz goes to the XCI loader, while
    // PFS0-shaped (NSZ-style) .xcz containers fall back to the NSP loader.
    case FileType::XCZ: {
        FileSys::XCI probe{file, program_id, program_index};
        if (probe.GetStatus() == ResultStatus::Success &&
            probe.GetSecurePartitionNSP() != nullptr) {
            return std::make_unique<AppLoader_XCI>(std::move(file),
                                                   system.GetFileSystemController(),
                                                   system.GetContentProvider(), program_id,
                                                   program_index);
        }
        return std::make_unique<AppLoader_NSP>(std::move(file), system.GetFileSystemController(),
                                               system.GetContentProvider(), program_id,
                                               program_index);
    }

    // NX NAX (NintendoAesXts) file format.
    case FileType::NAX:
        return std::make_unique<AppLoader_NAX>(std::move(file));

    // NX NSP (Nintendo Submission Package) file format
    case FileType::NSP:
    case FileType::NSZ:
        return std::make_unique<AppLoader_NSP>(std::move(file), system.GetFileSystemController(),
                                               system.GetContentProvider(), program_id,
                                               program_index);

    // NX KIP (Kernel Internal Process) file format
    case FileType::KIP:
        return std::make_unique<AppLoader_KIP>(std::move(file));

    // NUP (NX Package) container format.
    case FileType::NUP:
        return std::make_unique<AppLoader_NUP>(std::move(file), switched_index, target_program_id);

    // NX game archive.
    case FileType::NX:
        return std::make_unique<AppLoader_NX>(system, std::move(file), program_id, program_index);

    // NX deconstructed ROM directory.
    case FileType::DeconstructedRomDirectory: {
        bool base_romfs_only = false;
        if (switched_index) {
            if (auto other = FindLooseProgramMain(file, *switched_index, &base_romfs_only,
                                                  target_program_id)) {
                LOG_INFO(Loader, "Program index {} boots {}", *switched_index,
                         other->GetFullPath());
                file = std::move(other);
            } else {
                LOG_ERROR(Loader, "Loose directory has no program index {}",
                          *switched_index);
                return nullptr;
            }
        }
        return std::make_unique<AppLoader_DeconstructedRomDirectory>(std::move(file), false,
                                                                      base_romfs_only);
    }

    default:
        return nullptr;
    }
}

std::unique_ptr<AppLoader> GetLoader(Core::System& system, FileSys::VirtualFile file,
                                     u64 program_id, std::size_t program_index,
                                     std::optional<std::size_t> switched_index,
                                     u64 target_program_id) {
    return ResolveProgramTarget(system, std::move(file), program_id,
                                switched_index.value_or(program_index),
                                switched_index ? std::optional{target_program_id} : std::nullopt);
}

std::unique_ptr<AppLoader> ResolveProgramTarget(Core::System& system, FileSys::VirtualFile file,
                                                u64 running_id, std::size_t index,
                                                std::optional<u64> requested_id) {
    if (!file) {
        return nullptr;
    }
    const u64 target_id = requested_id.value_or(0);
    if (requested_id &&
        (index > 0xff || (target_id && target_id - FileSys::GetBaseTitleID(target_id) != index))) {
        return nullptr;
    }
    u64 lookup_id = running_id;
    std::size_t lookup_index = index;
    if (requested_id)
        lookup_id = FileSys::GetBaseTitleID(running_id);
    if (target_id != 0) {
        lookup_id = target_id;
        lookup_index = 0;
    }
    FileType type = IdentifyFile(file);
    const FileType filename_type = GuessFromFilename(file->GetName());

    // A "main" inside an ExeFS directory is also a valid NSO, but loading it alone skips
    // main.npdm, rtld and the sdk/subsdk modules. Load the whole directory instead.
    if (type == FileType::NSO && filename_type == FileType::DeconstructedRomDirectory &&
        IdentifyFileLoader<AppLoader_DeconstructedRomDirectory>(file)) {
        type = FileType::DeconstructedRomDirectory;
    }

    // Special case: 00 is either a NCA or NAX.
    if (type != filename_type && !(file->GetName() == "00" && type == FileType::NAX)) {
        LOG_WARNING(Loader, "File {} has a different type ({}) than its extension.",
                    file->GetName(), GetFileTypeString(type));
        if (FileType::Unknown == type) {
            type = filename_type;
        }
    }

    LOG_DEBUG(Loader, "Loading file {} as {}...", file->GetName(), GetFileTypeString(type));

    auto loader = GetFileLoader(system, std::move(file), type, lookup_id, lookup_index,
                                requested_id ? std::optional{index} : std::nullopt, target_id);
    if (loader)
        loader->PrepareForLaunch(system);
    u64 provider_id = target_id;
    if (!provider_id && running_id) {
        provider_id = FileSys::GetBaseTitleIDWithProgramIndex(running_id, index);
    }
    if (requested_id && loader) {
        u64 local_id{};
        if (loader->ReadProgramId(local_id) == ResultStatus::Success) {
            const auto local_index = local_id - FileSys::GetBaseTitleID(local_id);
            if (local_index != index || (target_id && target_id != local_id)) {
                loader.reset();
            } else {
                provider_id = local_id;
            }
        }
    }
    if (requested_id || index != 0) {
        if (const auto indexed = ResolveIndexedProgram(system, provider_id, index)) {
            auto installed = std::make_unique<AppLoader_NCA>(
                indexed->file, indexed->update_only ? indexed->program_id : 0, indexed->version);
            installed->PrepareForLaunch(system);
            if (!requested_id) {
                return installed;
            }
            u64 installed_id{};
            if (installed->ReadProgramId(installed_id) == ResultStatus::Success &&
                installed_id == provider_id && installed->MatchesPackageId(provider_id)) {
                FileSys::ProgramMetadata metadata;
                if (installed->ReadProgramMetadata(metadata) == ResultStatus::Success &&
                    metadata.GetTitleID() == provider_id) {
                    if (loader && loader->GetFileType() != FileType::NCA &&
                        loader->ReadProgramMetadata(metadata) == ResultStatus::Success)
                        installed->UseContainerCatalog(loader->ReadEmbeddedPatches());
                    return installed;
                }
            }
        }
    }
    return loader;
}

std::string ProgramLaunch::MissingRequiredPackage() const {
    for (const auto& row : patches) {
        if (!row.required_for_start)
            continue;
        if (row.explicitly_disabled) {
            const char* source = row.source == FileSys::PatchSource::External ? "ExternalUpdate"
                                 : row.edition_update                         ? "Edition"
                                                                              : "EmbeddedUpdate";
            return fmt::format("{}@{} ({:016X})", source, row.numeric_version, row.title_id);
        }
    }
    return {};
}

std::shared_ptr<ProgramLaunch> PrepareProgramLaunch(Core::System& system, FileSys::VirtualFile file,
                                                    u64 running_id, std::size_t index,
                                                    std::optional<u64> requested_id) {
    auto loader = ResolveProgramTarget(system, file, running_id, index, requested_id);
    if (!loader)
        return {};
    u64 id{};
    if (loader->ReadProgramId(id) != ResultStatus::Success && requested_id)
        return {};
    if (requested_id) {
        FileSys::ProgramMetadata metadata;
        if (loader->ReadProgramMetadata(metadata) != ResultStatus::Success ||
            metadata.GetTitleID() != id)
            return {};
    }
    const bool switch2 = loader->IsSwitch2Program();
    FileSys::PatchManager manager{id, system.GetFileSystemController(),
                                  system.GetContentProvider()};
    auto patches = loader->ReadPatches(manager);
    return std::make_shared<ProgramLaunch>(std::move(file), std::move(loader), id, switch2,
                                           std::move(patches), LaunchCatalog::Read(system, id));
}

LaunchCatalog LaunchCatalog::Read(Core::System& system, u64 id) {
    const auto& storage = system.GetContentProviderUnion();
    FileSys::PatchManager patches{id, system.GetFileSystemController(), storage};
    constexpr auto program = FileSys::ContentRecordType::Program;
    return {patches.GetGameVersion().value_or(0), storage.GetSlotForEntry(id, program),
            storage.GetSlotForEntry(FileSys::GetUpdateTitleID(id), program)};
}

std::optional<FileSys::VirtualFile> ReadUninstalledRomFS(AppLoader& loader) {
    if (loader.GetFileType() != FileType::NUP) {
        return std::nullopt;
    }
    FileSys::VirtualFile romfs;
    if (loader.ReadRomFS(romfs) != ResultStatus::Success) {
        return FileSys::VirtualFile{};
    }
    return romfs;
}

} // namespace Loader
