// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/loader/nup.h"

#include <algorithm>
#include <cstring>

#include "common/logging.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/file_sys/nup_container.h"
#include "core/file_sys/common_funcs.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/romfs_factory.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/loader/deconstructed_rom_directory.h"

namespace Loader {

namespace {

using FileSys::NupContainer;

// NACP stores 16 uncompressed language entries; map BCP-47 tags onto them.
struct LanguageSlot {
    std::string_view tag;
    std::size_t index;
};

constexpr std::array<LanguageSlot, 18> LanguageSlots{{
    {"en-us", 0},   {"en-gb", 1},  {"ja", 2},     {"fr", 3},     {"de", 4},
    {"es-419", 5},  {"es", 6},     {"it", 7},     {"nl", 8},     {"fr-ca", 9},
    {"pt", 10},     {"ru", 11},    {"ko", 12},    {"zh-hant", 13}, {"zh-hans", 14},
    {"pt-br", 15},  {"pl", 16},    {"th", 17},
}};

void CopyNameToEntry(FileSys::LanguageEntry& entry, std::string_view name) {
    const std::size_t length = std::min(name.size(), entry.application_name.size() - 1);
    std::memcpy(entry.application_name.data(), name.data(), length);
    entry.application_name[length] = '\0';
}

void CopyDeveloperToEntry(FileSys::LanguageEntry& entry, std::string_view developer) {
    const std::size_t length = std::min(developer.size(), entry.developer_name.size() - 1);
    std::memcpy(entry.developer_name.data(), developer.data(), length);
    entry.developer_name[length] = '\0';
}

std::unique_ptr<FileSys::NACP> BuildNacp(const NupContainer::PackageInfo& base,
                                         const std::string& version) {
    if (!base.nacp.empty()) {
        return std::make_unique<FileSys::NACP>(
            std::make_shared<FileSys::VectorVfsFile>(base.nacp, "control.nacp"));
    }
    // A package without a title name is still named after the dump it was made from.
    const std::string& effective_title =
        !base.title_name.empty() ? base.title_name : base.source_dump;
    if (effective_title.empty() && base.localized_titles.empty() && base.publisher.empty() &&
        version.empty()) {
        return nullptr;
    }
    auto nacp = std::make_unique<FileSys::NACP>();
    nacp->raw.supported_languages = static_cast<FileSys::SupportedLanguage>(0x3FFFF);

    for (const auto& [lang, name] : base.localized_titles) {
        for (const auto& slot : LanguageSlots) {
            // The uncompressed RawNACP only stores 16 entries; Polish/Thai exist
            // only in the compressed format, so they fall back to the default.
            if (slot.index < 16 && slot.tag == lang) {
                CopyNameToEntry(nacp->raw.language_entries.language_entries[slot.index], name);
            }
        }
    }
    if (!effective_title.empty()) {
        CopyNameToEntry(nacp->raw.language_entries.language_entries[0], effective_title);
    }
    if (!base.publisher.empty()) {
        for (auto& entry : nacp->raw.language_entries.language_entries) {
            CopyDeveloperToEntry(entry, base.publisher);
        }
    }
    if (!version.empty()) {
        const std::size_t length = std::min(version.size(), nacp->raw.version_string.size() - 1);
        std::memcpy(nacp->raw.version_string.data(), version.data(), length);
        nacp->raw.version_string[length] = '\0';
    }
    nacp->raw.save_data_owner_id = base.title_id;

    nacp->language_entries.resize(16);
    std::memcpy(nacp->language_entries.data(), nacp->raw.language_entries.language_entries.data(),
                sizeof(nacp->raw.language_entries.language_entries));
    return nacp;
}

u64 ExeFSProgramId(const FileSys::VirtualDir& exefs, u64 fallback) {
    const auto npdm = exefs ? exefs->GetFile("main.npdm") : nullptr;
    FileSys::ProgramMetadata metadata;
    return npdm && metadata.Load(npdm) == ResultStatus::Success ? metadata.GetTitleID() : fallback;
}

bool SameApplication(u64 left, u64 right) {
    return FileSys::GetBaseTitleID(FileSys::WithPlatformOf(left, right)) ==
           FileSys::GetBaseTitleID(right);
}

bool IsLegacyUpdateOfNativeBase(const FileSys::VirtualDir& base,
                                const FileSys::VirtualDir& update) {
    FileSys::ProgramMetadata base_program, update_program;
    const auto base_npdm = base->GetFile("main.npdm");
    const auto update_npdm = update->GetFile("main.npdm");
    return base_npdm && update_npdm && base_program.Load(base_npdm) == ResultStatus::Success &&
           update_program.Load(update_npdm) == ResultStatus::Success && base_program.IsSwitch2() &&
           !update_program.IsSwitch2() &&
           SameApplication(base_program.GetTitleID(), update_program.GetTitleID());
}

std::optional<std::size_t> FindLegacyUpdate(FileSys::NupContainer& nup, std::size_t selected,
                                            u64 family, bool optional_updates) {
    const auto& packages = nup.GetPackages();
    std::optional<std::size_t> legacy_update;
    for (std::size_t i = 0; i < packages.size(); ++i) {
        const auto& p = packages[i];
        if (p.kind != NupContainer::PackageKind::Update || i == selected ||
            nup.IsEditionProgram(i) ||
            (optional_updates &&
             FileSys::IsAddonDisabled(family, fmt::format("Update@{}", p.version)))) {
            continue;
        }
        const auto exefs = nup.GetExeFSDir(i);
        if (!exefs || !exefs->GetFile("main")) {
            continue;
        }
        const auto id = ExeFSProgramId(exefs, p.title_id);
        if (SameApplication(id, family) && id == FileSys::GetBaseTitleID(id) &&
            (!legacy_update || p.version > packages[*legacy_update].version)) {
            legacy_update = i;
        }
    }
    return legacy_update;
}

std::string DecodeVersion(u32 version) {
    if (version == 0) {
        return {};
    }
    return fmt::format("{}.{}.{}", version >> 16, (version >> 8) & 0xFF, version & 0xFF);
}

} // namespace

NupBootProgram SelectNupBootProgram(FileSys::NupContainer& nup,
                                    std::optional<std::size_t> switched_index) {
    NupBootProgram boot;
    const auto& packages = nup.GetPackages();
    boot.base_index = nup.FindBasePackage();
    boot.update_index = nup.FindEnabledUpdatePackage();
    boot.data_update_index = boot.update_index;
    const auto base = boot.base_index ? nup.GetExeFSDir(*boot.base_index) : nullptr;
    const auto update = boot.update_index ? nup.GetExeFSDir(*boot.update_index) : nullptr;
    const auto selected = update && !(base && IsLegacyUpdateOfNativeBase(base, update))
                              ? boot.update_index
                              : boot.base_index;
    if (!selected) {
        return {};
    }
    boot.exefs = nup.GetExeFSDir(*selected);
    if (!boot.exefs) {
        return {};
    }
    boot.program_index = base ? boot.base_index : selected;
    const auto family = packages[*boot.program_index].title_id;
    boot.program_id = ExeFSProgramId(boot.exefs, packages[*selected].title_id);
    if (boot.program_id != family && !packages[*selected].nacp.empty()) {
        boot.program_index = selected;
    }
    boot.edition_program = nup.IsEditionProgram(*selected);
    const auto legacy = boot.edition_program ? nup.GetLegacyExeFSDir(*selected) : nullptr;
    if (boot.edition_program) {
        auto romfs = nup.GetEditionRomFSDir(*selected);
        if (legacy) {
            boot.edition_romfs = std::move(romfs);
        } else {
            boot.edition_overlay = std::move(romfs);
        }
        boot.program_index = selected;
    }
    if (!base && !boot.edition_program && (boot.program_id >> 56) == 1 &&
        switched_index != std::size_t{0}) {
        auto edition = nup.GetPackageSubdirectory(*selected, "program1");
        if (!edition) {
            const auto wrapper = nup.GetPackageSubdirectory(*selected, "program");
            edition = wrapper ? wrapper->GetSubdirectory("program1") : nullptr;
        }
        const auto exefs = edition ? edition->GetSubdirectory("exefs") : nullptr;
        const auto npdm = exefs ? exefs->GetFile("main.npdm") : nullptr;
        FileSys::ProgramMetadata metadata;
        if (npdm && exefs->GetFile("main") && metadata.Load(npdm) == ResultStatus::Success &&
            metadata.IsSwitch2() &&
            metadata.GetTitleID() ==
                FileSys::GetBaseTitleIDWithProgramIndex(
                    FileSys::WithPlatformOf(boot.program_id, 0x0400000000000000ULL), 1)) {
            boot.program_id = metadata.GetTitleID();
            boot.exefs = exefs;
            boot.edition_overlay = edition->GetSubdirectory("romfs");
            boot.control = edition->GetFileRelative("control/Acd_1/control.nacp");
        }
    }

    const auto legacy_update = boot.edition_program && !legacy
                                   ? FindLegacyUpdate(nup, *selected, family, base != nullptr)
                                   : std::nullopt;
    if (legacy_update && !nup.GetRomFSDir(*selected)) {
        boot.data_update_index = legacy_update;
    }
    if (!switched_index ||
        boot.program_id - FileSys::GetBaseTitleID(boot.program_id) == *switched_index) {
        return boot;
    }

    const auto choose = [&](std::size_t index, const FileSys::VirtualDir& exefs, u64 fallback) {
        if (!exefs || !exefs->GetFile("main") || !exefs->GetFile("main.npdm")) {
            return false;
        }
        const u64 id = ExeFSProgramId(exefs, fallback);
        if (!SameApplication(id, family) || id - FileSys::GetBaseTitleID(id) != *switched_index) {
            return false;
        }
        boot.program_id = id;
        boot.program_index = index;
        boot.exefs = exefs;
        boot.switch1_program = *switched_index == 0;
        boot.edition_program = false;
        boot.edition_romfs.reset();
        boot.edition_overlay.reset();
        boot.control.reset();
        return true;
    };
    if (choose(*selected, legacy, FileSys::GetBaseTitleID(family))) {
        boot.program_index = boot.base_index.value_or(*selected);
        boot.control = nup.GetLegacyControl(*selected);
        if (!boot.control && boot.base_index) {
            boot.control = nup.GetLegacyControl(*boot.base_index);
        }
        return boot;
    }
    if (legacy_update && choose(*legacy_update, nup.GetExeFSDir(*legacy_update),
                                packages[*legacy_update].title_id)) {
        boot.update_index = legacy_update;
        boot.data_update_index = legacy_update;
        return boot;
    }
    if (update && choose(*boot.update_index, update, packages[*boot.update_index].title_id)) {
        return boot;
    }
    for (std::size_t i = 0; i < packages.size(); ++i) {
        if (packages[i].kind != NupContainer::PackageKind::Base ||
            !SameApplication(packages[i].title_id, family)) {
            continue;
        }
        const auto fallback =
            boot.edition_program && i == boot.base_index && selected != boot.base_index
                ? FileSys::GetBaseTitleID(family)
                : packages[i].title_id;
        if (choose(i, nup.GetExeFSDir(i), fallback)) {
            boot.base_index = i;
            boot.base_romfs_only = true;
            if (boot.switch1_program) {
                boot.control = nup.GetLegacyControl(i);
            }
            return boot;
        }
    }
    return {};
}

AppLoader_NUP::AppLoader_NUP(FileSys::VirtualFile file_, std::optional<std::size_t> switched_index)
    : AppLoader(std::move(file_)), nup(std::make_unique<NupContainer>(file)) {
    if (nup->GetStatus() != ResultStatus::Success) {
        return;
    }

    auto boot = SelectNupBootProgram(*nup, switched_index);
    update_index = boot.update_index;
    if (!boot.program_index || boot.exefs == nullptr) {
        LOG_ERROR(Loader, "NUP container has no package with a usable ExeFS");
        return;
    }

    const auto& program = nup->GetPackages()[*boot.program_index];
    base_title_id = boot.program_id;
    const auto exefs = boot.exefs;
    if (!exefs->GetFile("main") || !exefs->GetFile("main.npdm")) {
        return;
    }
    has_program = true;
    secondary_loader = std::make_unique<AppLoader_DeconstructedRomDirectory>(exefs, true);
    base_index = boot.base_index;
    data_update_index = boot.data_update_index;
    edition_romfs = std::move(boot.edition_romfs);
    legacy_edition_overlay = std::move(boot.edition_overlay);
    base_romfs_only = boot.base_romfs_only;

    if (update_index && !base_romfs_only) {
        const auto& update = nup->GetPackages()[*update_index];
        display_version = update.display_version.empty() ? DecodeVersion(update.version)
                                                         : update.display_version;
    } else {
        display_version = program.display_version.empty() ? DecodeVersion(program.version)
                                                          : program.display_version;
    }
    const auto& control_package =
        !base_romfs_only && update_index &&
                nup->GetPackages()[*update_index].title_id == base_title_id &&
                !nup->GetPackages()[*update_index].nacp.empty()
            ? nup->GetPackages()[*update_index]
            : program;
    nacp_file = boot.control ? std::make_unique<FileSys::NACP>(boot.control)
                             : BuildNacp(control_package, display_version);
    if (!boot.control && !program.nacp.empty()) {
        title_override = program.title_name;
    }
    if (nacp_file != nullptr && !program.icon.empty()) {
        icon_file = std::make_shared<FileSys::VectorVfsFile>(program.icon, "icon.dat");
    } else if (nacp_file != nullptr) {
        for (const auto& [lang, icon] : program.localized_icons) {
            if (lang == "en-us") {
                icon_file = std::make_shared<FileSys::VectorVfsFile>(icon, "icon_" + lang + ".dat");
                break;
            }
        }
        if (icon_file == nullptr && !program.localized_icons.empty()) {
            icon_file = std::make_shared<FileSys::VectorVfsFile>(
                program.localized_icons.front().second, "icon.dat");
        }
    }
}

AppLoader_NUP::~AppLoader_NUP() = default;

FileType AppLoader_NUP::IdentifyType(const FileSys::VirtualFile& nup_file) {
    return FileSys::NupContainer::IsNupFile(nup_file) ? FileType::NUP : FileType::Error;
}

AppLoader::LoadResult AppLoader_NUP::Load(Kernel::KProcess& process, Core::System& system) {
    if (is_loaded) {
        return {ResultStatus::ErrorAlreadyLoaded, {}};
    }
    if (nup->GetStatus() != ResultStatus::Success) {
        return {nup->GetStatus(), {}};
    }
    if (!has_program || secondary_loader == nullptr) {
        return {ResultStatus::ErrorNUPNoBasePackage, {}};
    }

    const auto result = secondary_loader->Load(process, system);
    if (result.first != ResultStatus::Success) {
        return result;
    }

    // Switch 2 edition programs can retain their Switch 1 application's DLC IDs.
    const u64 addon_application_id = nacp_file && nacp_file->GetDLCBaseTitleId() != 0
                                         ? FileSys::GetBaseTitleID(nacp_file->GetDLCBaseTitleId())
                                         : base_title_id;
    std::vector<FileSys::BootContent> boot_content;
    if (!FileSys::IsAddonDisabled(base_title_id, "DLC")) {
        for (auto& [id, romfs] : nup->GetAddonRomFS(addon_application_id)) {
            boot_content.push_back({id, FileSys::ContentRecordType::Data, std::move(romfs)});
        }
    }
    for (auto& [id, romfs] : nup->GetSiblingProgramRomFS(base_index)) {
        boot_content.push_back({id, FileSys::ContentRecordType::Program, std::move(romfs)});
    }
    if (edition_romfs != nullptr) {
        if (auto legacy = MergedLegacyRomFS()) {
            boot_content.push_back({FileSys::GetBaseTitleIDWithProgramIndex(base_title_id, 0),
                                    FileSys::ContentRecordType::Program, std::move(legacy)});
        }
    }

    auto& fs = system.GetFileSystemController();
    if (fs.RegisterProcess(process.GetProcessId(), base_title_id,
            std::make_shared<FileSys::RomFSFactory>(*this, system.GetContentProvider(), fs))
            .IsError() ||
        fs.SetProcessBootContent(process.GetProcessId(), std::move(boot_content)).IsError()) {
        return {ResultStatus::ErrorNotInitialized, {}};
    }

    is_loaded = true;
    return result;
}

ResultStatus AppLoader_NUP::VerifyIntegrity(
    std::function<bool(size_t, size_t)> progress_callback) {
    if (nup->GetStatus() != ResultStatus::Success) {
        return nup->GetStatus();
    }
    return nup->VerifyIntegrity(std::move(progress_callback));
}

std::vector<FileSys::Patch> AppLoader_NUP::ReadEmbeddedPatches() const {
    std::vector<FileSys::Patch> patches;
    if (nup->GetStatus() != ResultStatus::Success) {
        return patches;
    }
    const auto& packages = nup->GetPackages();
    const auto first_base = nup->FindBasePackage();
    const bool nx_base = first_base && (packages[*first_base].title_id >> 56) == 0x01;

    // Every update is listed, newest first, so the Add-Ons tab can pick an older one or none.
    std::vector<std::size_t> updates;
    for (std::size_t i = 0; i < packages.size(); ++i) {
        if (packages[i].kind == NupContainer::PackageKind::Update) {
            updates.push_back(i);
        }
    }
    std::ranges::sort(updates, [&](std::size_t a, std::size_t b) {
        return packages[a].version > packages[b].version;
    });
    for (const auto index : updates) {
        const auto& package = packages[index];
        // A Switch 2 build packed as the update of a Switch 1 base (Super Mario Galaxy 2) is the
        // game's Switch 2 Edition; switching it off boots the Switch 1 version.
        const bool edition = nx_base && (package.title_id >> 56) == 0x04;
        patches.push_back({.enabled = update_index == index,
                           .name = edition ? "Switch 2 Edition" : "Update",
                           .version = package.display_version.empty()
                                          ? DecodeVersion(package.version)
                                          : package.display_version,
                           .type = FileSys::PatchType::Update,
                           .program_id = base_title_id,
                           .title_id = package.title_id,
                           .source = FileSys::PatchSource::Embedded,
                           .numeric_version = package.version});
    }
    // A Switch 2 Edition program (0400... ending in its program index): shown only, booting the
    // Switch 1 program instead is not supported.
    if (has_program && (base_title_id >> 56) == 0x04 &&
        FileSys::GetBaseTitleID(base_title_id) != base_title_id) {
        patches.push_back({.enabled = true,
                           .name = "Switch 2 Edition",
                           .version = {},
                           .type = FileSys::PatchType::Edition,
                           .program_id = base_title_id,
                           .title_id = base_title_id,
                           .source = FileSys::PatchSource::Embedded});
    }
    const u64 application_id = nacp_file && nacp_file->GetDLCBaseTitleId() != 0
                                   ? FileSys::GetBaseTitleID(nacp_file->GetDLCBaseTitleId())
                                   : base_title_id;
    const bool dlc_enabled = !FileSys::IsAddonDisabled(base_title_id, "DLC");
    for (const auto index : nup->FindAddonPackages(application_id)) {
        const auto& package = packages[index];
        patches.push_back({.enabled = dlc_enabled,
                           .name = "DLC",
                           .version = fmt::format("{}", package.title_id & 0x7FF),
                           .type = FileSys::PatchType::DLC,
                           .program_id = application_id,
                           .title_id = package.title_id,
                           .source = FileSys::PatchSource::Embedded,
                           .numeric_version = package.version});
    }
    return patches;
}

FileSys::VirtualDir AppLoader_NUP::MergedLegacyRomFS() {
    const auto base_romfs = base_index ? nup->GetRomFSDir(*base_index) : FileSys::VirtualDir{};
    const auto update_romfs = data_update_index && !base_romfs_only
                                  ? nup->GetRomFSDir(*data_update_index)
                                  : FileSys::VirtualDir{};
    // A standalone update carries the complete merged tree; a base+update pair
    // overlays the update onto the base (SPEC §4.1.4).
    return FileSys::NupContainer::MergeShadowDirs(base_romfs, update_romfs);
}

ResultStatus AppLoader_NUP::ReadRomFS(FileSys::VirtualFile& out_file) {
    const auto merged = edition_romfs ? edition_romfs
                                      : NupContainer::MergeShadowDirs(MergedLegacyRomFS(),
                                                                      legacy_edition_overlay);
    if (merged == nullptr) {
        return ResultStatus::ErrorNoRomFS;
    }
    out_file = FileSys::CreateRomFS(merged);
    if (out_file == nullptr) {
        return ResultStatus::ErrorNoRomFS;
    }
    return ResultStatus::Success;
}

bool AppLoader_NUP::IsRomFSUpdatable() const {
    // The update is already merged into the exposed RomFS.
    return false;
}

ResultStatus AppLoader_NUP::ReadProgramId(u64& out_program_id) {
    if (!has_program) {
        return ResultStatus::ErrorNotInitialized;
    }
    out_program_id = base_title_id;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadProgramIds(std::vector<u64>& out_program_ids) {
    if (!has_program) {
        return ResultStatus::ErrorNotInitialized;
    }
    out_program_ids.push_back(base_title_id);
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadProgramMetadata(FileSys::ProgramMetadata& out) {
    return secondary_loader ? secondary_loader->ReadProgramMetadata(out)
                            : ResultStatus::ErrorNotInitialized;
}

ResultStatus AppLoader_NUP::ReadIcon(std::vector<u8>& buffer) {
    if (icon_file == nullptr) {
        return ResultStatus::ErrorNoIcon;
    }
    buffer = icon_file->ReadAllBytes();
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadTitle(std::string& title) {
    if (nacp_file == nullptr) {
        return ResultStatus::ErrorNoControl;
    }
    title = title_override.empty() ? nacp_file->GetApplicationName() : title_override;
    if (title.empty()) {
        return ResultStatus::ErrorNoControl;
    }
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadDisplayVersion(std::string& version) {
    if (nacp_file == nullptr) {
        return ResultStatus::ErrorNoControl;
    }
    // Keep authentic control bytes intact while honoring the selected update and UI overrides.
    version = display_version.empty() ? nacp_file->GetVersionString() : display_version;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadControlData(FileSys::NACP& control) {
    if (nacp_file == nullptr) {
        return ResultStatus::ErrorNoControl;
    }
    control = *nacp_file;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NUP::ReadNSOModules(Modules& modules) {
    if (secondary_loader == nullptr) {
        return ResultStatus::ErrorNotInitialized;
    }
    return secondary_loader->ReadNSOModules(modules);
}

} // namespace Loader
