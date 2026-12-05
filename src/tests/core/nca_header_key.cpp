// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/common_funcs.h"
#include "common/fs/path_util.h"
#include "common/hex_util.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/crypto/key_manager.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/fssystem/fssystem_nca_header.h"
#include "core/file_sys/nca_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/loader/loader.h"
#include "core/loader/nsp.h"
#include "core/test_seam.h"
#include "frontend_common/firmware_manager.h"
#include "tests/core/system_test_context.h"

namespace {

using namespace FileSys;

class UnreadableFile final : public VectorVfsFile {
public:
    using VectorVfsFile::VectorVfsFile;
    std::size_t Read(u8*, std::size_t, std::size_t) const override {
        return 0;
    }
};

class ShortReadFile final : public VectorVfsFile {
public:
    using VectorVfsFile::VectorVfsFile;
    std::size_t GetSize() const override {
        return 0xC00;
    }
};

Loader::ResultStatus StatusOf(std::vector<u8> bytes) {
    return NCA{std::make_shared<VectorVfsFile>(std::move(bytes))}.GetStatus();
}

std::vector<u8> PlaintextHeader(u32 magic, u32 sdk_addon_version) {
    std::vector<u8> bytes(0xC00);
    NcaHeader header{};
    header.magic = magic;
    header.sdk_addon_version = sdk_addon_version;
    std::memcpy(bytes.data(), &header, sizeof(header));
    return bytes;
}

std::vector<u8> Switch2Header() {
    std::vector<u8> bytes(0xC00);
    std::mt19937 random{153};
    std::ranges::generate(bytes, [&random] { return static_cast<u8>(random()); });
    constexpr std::array<u8, 16> prefix{'N', 'H', 'R', '0', 1};
    std::ranges::copy(prefix, bytes.begin() + 0x200);
    return bytes;
}

using Files = std::vector<std::pair<std::string, std::vector<u8>>>;

std::vector<u8> MakePartition(const Files& files) {
    std::vector<u8> bytes(0x10 + files.size() * 0x18);
    std::string names;
    u64 offset = 0;
    for (std::size_t i = 0; i < files.size(); ++i) {
        const u64 entry[]{offset, files[i].second.size(), names.size()};
        std::memcpy(bytes.data() + 0x10 + i * 0x18, entry, sizeof(entry));
        names += files[i].first + '\0';
        offset += files[i].second.size();
    }
    const u32 header[]{Common::MakeMagic('P', 'F', 'S', '0'), static_cast<u32>(files.size()),
                       static_cast<u32>(names.size()), 0};
    std::memcpy(bytes.data(), header, sizeof(header));
    bytes.insert(bytes.end(), names.begin(), names.end());
    for (const auto& file : files) {
        bytes.insert(bytes.end(), file.second.begin(), file.second.end());
    }
    return bytes;
}

std::vector<u8> MakeNcaWithSection(u64 title_id, NcaHeader::ContentType type,
                                   NcaFsHeader::FsType fs_type, const std::vector<u8>& pfs) {
    std::vector<u8> partition(0x1000);
    partition.insert(partition.end(), pfs.begin(), pfs.end());
    NcaHeader header{};
    header.magic = NcaHeader::MagicDecrypted;
    header.content_type = type;
    header.program_id = title_id;
    header.sdk_addon_version = 0x000C0000;
    header.fs_info[0].start_sector = 6;
    header.fs_info[0].end_sector = 6 + static_cast<u32>((partition.size() + 0x1FF) / 0x200);
    NcaFsHeader fs{};
    fs.version = 2;
    fs.fs_type = fs_type;
    fs.hash_type = NcaFsHeader::HashType::HierarchicalSha256Hash;
    fs.encryption_type = NcaFsHeader::EncryptionType::None;
    auto& sha = fs.hash_data.hierarchical_sha256_data;
    sha.hash_block_size = 0x1000;
    sha.hash_layer_count = 2;
    sha.hash_layer_region[0].size = 0x20;
    sha.hash_layer_region[1].offset = 0x1000;
    sha.hash_layer_region[1].size = pfs.size();
    std::vector<u8> bytes(0xC00);
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), &fs, sizeof(fs));
    bytes.insert(bytes.end(), partition.begin(), partition.end());
    bytes.resize(std::size_t{header.fs_info[0].end_sector} * 0x200);
    return bytes;
}

std::vector<u8> MakeNca(u64 title_id, NcaHeader::ContentType type, const Files& contents) {
    return MakeNcaWithSection(title_id, type, NcaFsHeader::FsType::PartitionFs,
                              MakePartition(contents));
}

void InstallSystemTitle(const std::filesystem::path& registered, u64 title_id, TitleType title_type,
                        ContentRecordType record_type, u8 nca_id, const std::vector<u8>& content) {
    CNMTHeader header{};
    header.title_id = title_id;
    header.type = title_type;
    header.table_offset = sizeof(OptionalHeader);
    header.number_content_entries = 1;
    ContentRecord record{};
    record.nca_id.fill(nca_id);
    record.type = record_type;
    const CNMT cnmt{header, {}, {record}, {}};
    const auto write = [&registered](const std::string& name, const std::vector<u8>& bytes) {
        std::ofstream{registered / name, std::ios::binary}.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    write(Common::HexToString(record.nca_id, false) + ".nca", content);
    NcaID meta_id;
    meta_id.fill(static_cast<u8>(~nca_id));
    write(Common::HexToString(meta_id, false) + ".cnmt.nca",
          MakeNca(title_id, NcaHeader::ContentType::Meta, {{"title.cnmt", cnmt.Serialize()}}));
}

Loader::ResultStatus LoadNsp(const Files& files) {
    const auto file = std::make_shared<VectorVfsFile>(MakePartition(files), "test.nsp");
    ScopedSystemTestContext environment;
    Core::System system;
    ContentProviderUnion content_provider;
    Kernel::KProcess process{system.Kernel()};
    Loader::AppLoader_NSP loader{file, system.GetFileSystemController(), content_provider, 0, 0};
    return loader.Load(process, system).first;
}

} // namespace

TEST_CASE("NCA asks for the header key only when the header needs it", "[core][file_sys][nca_header_key]") {
    const auto& keys = Core::Crypto::KeyManager::Instance();
    if (keys.HasKey(Core::Crypto::S256KeyType::Header) ||
        keys.HasKey(Core::Crypto::S128KeyType::KeyArea, 0, 0)) {
        SKIP("Console keys are installed");
    }

    SECTION("A full-size header that is not plaintext needs the header key") {
        CHECK(StatusOf(std::vector<u8>(0xC00, 0xA5)) == Loader::ResultStatus::ErrorMissingHeaderKey);
    }

    SECTION("A file shorter than a header is damaged") {
        CHECK(StatusOf(std::vector<u8>(0x100, 0xA5)) == Loader::ResultStatus::ErrorBadNCAHeader);
    }

    SECTION("A file that ends inside the FS headers is damaged") {
        CHECK(StatusOf(std::vector<u8>(0x400, 0xA5)) == Loader::ResultStatus::ErrorBadNCAHeader);
        CHECK(StatusOf(std::vector<u8>(0xBFF, 0xA5)) == Loader::ResultStatus::ErrorBadNCAHeader);
    }

    SECTION("A file that reads short of its reported size is damaged") {
        const NCA nca{std::make_shared<ShortReadFile>(std::vector<u8>(0x400, 0xA5))};
        CHECK(nca.GetStatus() == Loader::ResultStatus::ErrorBadNCAHeader);
    }

    SECTION("A header that cannot be read is damaged") {
        const NCA nca{std::make_shared<UnreadableFile>(std::vector<u8>(0xC00, 0xA5))};
        CHECK(nca.GetStatus() == Loader::ResultStatus::ErrorBadNCAHeader);
    }

    SECTION("A rejected plaintext header does not ask for keys") {
        for (const u32 magic : {NcaHeader::Magic0, NcaHeader::Magic1, NcaHeader::Magic2,
                                NcaHeader::Magic3, NcaHeader::MagicDecrypted}) {
            INFO("magic " << magic);
            CHECK(StatusOf(PlaintextHeader(magic, 0)) == Loader::ResultStatus::ErrorBadNCAHeader);
        }
    }

    SECTION("Readable plaintext headers keep their own diagnostics") {
        CHECK(StatusOf(PlaintextHeader(NcaHeader::Magic3, 0x000C0000)) ==
              Loader::ResultStatus::ErrorMissingKeyAreaKey);
        CHECK(StatusOf(PlaintextHeader(NcaHeader::MagicDecrypted, 0x000C0000)) ==
              Loader::ResultStatus::Success);
    }
}

TEST_CASE("A Switch 2 NCA is reported as an unsupported format", "[core][file_sys][nca_header_key]") {
    CHECK(StatusOf(Switch2Header()) == Loader::ResultStatus::ErrorSwitch2NcaFormat);
}

TEST_CASE("Firmware install counts the Switch 2 NCAs among its source files", "[home-menu]") {
    const auto file = [](std::vector<u8> bytes) -> VirtualFile {
        return std::make_shared<VectorVfsFile>(std::move(bytes));
    };
    CHECK(FirmwareManager::CountSwitch2Ncas({}) == 0);
    CHECK(FirmwareManager::CountSwitch2Ncas({file(std::vector<u8>(0xC00, 0xA5))}) == 0);
    CHECK(FirmwareManager::CountSwitch2Ncas({file(std::vector<u8>(0xC00, 0xA5)), nullptr,
                                             file(Switch2Header()), file(Switch2Header())}) == 2);
}

TEST_CASE("NSP launch reports the missing header key of its metadata NCA",
          "[core][loader][nca_header_key]") {
    const auto& keys = Core::Crypto::KeyManager::Instance();
    if (keys.HasKey(Core::Crypto::S256KeyType::Header)) {
        SKIP("Console keys are installed");
    }
    CHECK(LoadNsp({{"0123456789abcdef0123456789abcdef.cnmt.nca", std::vector<u8>(0xC00, 0)}}) ==
          Loader::ResultStatus::ErrorMissingHeaderKey);
}

TEST_CASE("NSP launch rejects a title ID 0 program from update metadata",
          "[core][loader][nca_header_key]") {
    if (Core::Crypto::KeyManager::KeyFileExists(false)) {
        SKIP("A key file is installed");
    }
    // Update metadata keeps the program out of the Application lookup, so only the title ID check
    // rejects it.
    CNMTHeader header{};
    header.title_id = 0x0100000000010000;
    header.type = TitleType::Update;
    header.table_offset = sizeof(OptionalHeader);
    header.number_content_entries = 1;
    ContentRecord record{};
    record.nca_id.fill(0x11);
    record.type = ContentRecordType::Program;
    const CNMT cnmt{header, {}, {record}, {}};
    CHECK(LoadNsp({{"meta.cnmt.nca", MakeNca(header.title_id, NcaHeader::ContentType::Meta,
                                              {{"test.cnmt", cnmt.Serialize()}})},
                   {"11111111111111111111111111111111.nca",
                    MakeNca(0, NcaHeader::ContentType::Program, {{"main", {0}}})}}) ==
          Loader::ResultStatus::ErrorNSPMissingProgramNCA);
}

TEST_CASE("NSP reports its program title when the program has no NPDM",
          "[core][loader][nca_header_key]") {
    if (Core::Crypto::KeyManager::KeyFileExists(false)) {
        SKIP("A key file is installed");
    }
    constexpr u64 title = 0x0100000000020000;
    CNMTHeader header{};
    header.title_id = title;
    header.type = TitleType::Application;
    header.table_offset = sizeof(OptionalHeader);
    header.number_content_entries = 1;
    ContentRecord record{};
    record.nca_id.fill(0x22);
    record.type = ContentRecordType::Program;
    const CNMT cnmt{header, {}, {record}, {}};
    const auto file = std::make_shared<VectorVfsFile>(
        MakePartition({{"meta.cnmt.nca", MakeNca(title, NcaHeader::ContentType::Meta,
                                                 {{"test.cnmt", cnmt.Serialize()}})},
                       {"22222222222222222222222222222222.nca",
                        MakeNca(title, NcaHeader::ContentType::Program, {{"data", {0}}})}}),
        "test.nsp");
    ScopedSystemTestContext environment;
    Core::System system;
    ContentProviderUnion content_provider;
    Loader::AppLoader_NSP loader{file, system.GetFileSystemController(), content_provider, 0, 0};
    u64 id{};
    REQUIRE(loader.ReadProgramId(id) == Loader::ResultStatus::Success);
    CHECK(id == title);
}

TEST_CASE("Extracted NSP launch reaches the ExeFS loader without a title ID",
          "[core][loader][nca_header_key]") {
    CHECK(LoadNsp({{"main", {0}}, {"main.npdm", {0}}}) == Loader::ResultStatus::ErrorBadNPDMHeader);
}

TEST_CASE("Direct NCA application registration excludes both firmware namespaces", "[home-menu]") {
    ScopedSystemTestContext environment;
    Core::System system;
    FileSys::ManualContentProvider manual;
    for (const u64 id : {0x0100000000001000ULL, 0x0400000000001000ULL,
                         0x0100123456780000ULL}) {
        auto file = std::make_shared<FileSys::VectorVfsFile>(
            MakeNca(id, NcaHeader::ContentType::Program, {{"main", {1}}, {"main.npdm", {2}}}),
            "program.nca");
        auto loader = Loader::GetLoader(system, file);
        REQUIRE(loader);
        REQUIRE(loader->GetFileType() == Loader::FileType::NCA);
        manual.RegisterApplicationNca(*loader, file);
        CHECK(manual.HasEntry(id, FileSys::ContentRecordType::Program) == (id == 0x0100123456780000ULL));
    }
}

namespace {

constexpr u64 Switch1 = 0x0100000000000000;
constexpr u64 Switch2 = 0x0400000000000000;

enum class VersionArchive { None, Valid, NoRomFS, WrongSize, ShortRead, Oversized };

Service::Set::FirmwareVersionFormat PlatformVersion(u64 platform) {
    Service::Set::FirmwareVersionFormat version{};
    const std::string display = platform == Switch2 ? "23.0.1" : "22.1.0";
    version.major = platform == Switch2 ? 23 : 22;
    version.minor = platform == Switch2 ? 0 : 1;
    version.micro = platform == Switch2 ? 1 : 0;
    std::memcpy(version.display_version.data(), display.data(), display.size());
    return version;
}

void InstallSystemVersion(const std::filesystem::path& registered, u64 platform,
                          VersionArchive kind, u8 major = 0) {
    if (kind == VersionArchive::None) {
        return;
    }
    auto version = PlatformVersion(platform);
    if (major != 0) {
        version.major = major;
    }
    std::vector<u8> file(kind == VersionArchive::WrongSize ? 0x20 : sizeof(version));
    std::memcpy(file.data(), &version, file.size());
    const u64 title_id = platform | 0x809;
    const u8 nca_id = platform == Switch2 ? 0x31 : 0x51;
    if (kind == VersionArchive::NoRomFS) {
        InstallSystemTitle(registered, title_id, TitleType::SystemDataArchive,
                           ContentRecordType::Data, nca_id,
                           MakeNca(title_id, NcaHeader::ContentType::Data, {{"file", file}}));
        return;
    }
    auto romfs = CreateRomFS(std::make_shared<VectorVfsDirectory>(
                                 std::vector<VirtualFile>{
                                     std::make_shared<VectorVfsFile>(std::move(file), "file")},
                                 std::vector<VirtualDir>{}))
                     ->ReadAllBytes();
    if (kind == VersionArchive::Oversized) {
        constexpr std::size_t file_meta_offset_field = 0x38;
        constexpr std::size_t first_file_size_field = 0x10;
        u64 file_meta_offset{};
        std::memcpy(&file_meta_offset, romfs.data() + file_meta_offset_field,
                    sizeof(file_meta_offset));
        const u64 oversized = ~u64{0};
        std::memcpy(romfs.data() + file_meta_offset + first_file_size_field, &oversized,
                    sizeof(oversized));
    }
    if (kind == VersionArchive::ShortRead) {
        constexpr std::size_t data_offset_field = 0x48;
        const u64 past_the_end = 0x100000;
        std::memcpy(romfs.data() + data_offset_field, &past_the_end, sizeof(past_the_end));
    }
    InstallSystemTitle(registered, title_id, TitleType::SystemDataArchive, ContentRecordType::Data,
                       nca_id,
                       MakeNcaWithSection(title_id, NcaHeader::ContentType::Data,
                                          NcaFsHeader::FsType::RomFs, romfs));
}

void InstallHomeMenu(const std::filesystem::path& registered, u64 platform, bool readable) {
    const u8 nca_id = platform == Switch2 ? 0x32 : 0x52;
    const std::vector<u8> program =
        readable ? MakeNca(platform | 0x1000, NcaHeader::ContentType::Program,
                           {{"main", {1}}, {"main.npdm", {2}}})
                 : std::vector<u8>(0xC00, 0xA5);
    InstallSystemTitle(registered, platform | 0x1000, TitleType::SystemProgram,
                       ContentRecordType::Program, nca_id, program);
    InstallSystemTitle(registered, platform | 0x1009, TitleType::SystemProgram,
                       ContentRecordType::Program, nca_id + 1,
                       MakeNca(platform | 0x1009, NcaHeader::ContentType::Program,
                               {{"main", {1}}, {"main.npdm", {2}}}));
}

class HeadlessWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<Core::Frontend::GraphicsContext>();
    }
    bool IsShown() const override {
        return true;
    }
};

std::filesystem::path SystemRegistered() {
    const auto registered =
        Common::FS::GetEdenPath(Common::FS::EdenPath::NANDDir) / "system/Contents/registered";
    std::filesystem::create_directories(registered);
    return registered;
}

void LoadNand(Core::System& system) {
    system.SetFilesystem(std::make_shared<RealVfsFilesystem>());
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
}

}

TEST_CASE("Firmware version comes from the first readable SystemVersion", "[home-menu]") {
    const auto [switch2, switch1, expected] =
        GENERATE(table<VersionArchive, VersionArchive, u64>({
            {VersionArchive::Valid, VersionArchive::None, Switch2},
            {VersionArchive::None, VersionArchive::Valid, Switch1},
            {VersionArchive::Valid, VersionArchive::Valid, Switch2},
            {VersionArchive::NoRomFS, VersionArchive::Valid, Switch1},
            {VersionArchive::WrongSize, VersionArchive::Valid, Switch1},
            {VersionArchive::Valid, VersionArchive::WrongSize, Switch2},
            {VersionArchive::WrongSize, VersionArchive::None, 0},
            {VersionArchive::ShortRead, VersionArchive::Valid, Switch1},
            {VersionArchive::ShortRead, VersionArchive::None, 0},
            {VersionArchive::Oversized, VersionArchive::Valid, Switch1},
            {VersionArchive::Oversized, VersionArchive::None, 0},
        }));
    ScopedSystemTestContext environment;
    const auto registered = SystemRegistered();
    InstallSystemVersion(registered, Switch2, switch2);
    InstallSystemVersion(registered, Switch1, switch1);
    Core::System system;
    LoadNand(system);

    INFO("Switch 2 archive " << int(switch2) << ", Switch 1 archive " << int(switch1));
    const auto [firmware, result] = FirmwareManager::GetFirmwareVersion(system);
    if (expected == 0) {
        CHECK(result.IsError());
        return;
    }
    REQUIRE(result.IsSuccess());
    const auto version = PlatformVersion(expected);
    CHECK(firmware.major == version.major);
    CHECK(firmware.minor == version.minor);
    CHECK(firmware.micro == version.micro);
    CHECK(std::string(firmware.display_version.data()) ==
          std::string(version.display_version.data()));
}

TEST_CASE("Home Menu state names the readable Home Menu and keeps Switch 1 applets separate",
          "[home-menu]") {
    enum Nand {
        Empty,
        Garbage,
        Switch2Only,
        Switch1Only,
        Both,
        Switch2UnreadableWithSwitch1,
        Switch2Format,
        GarbageWithSwitch2Format,
        Switch1WithSwitch2Format,
    };
    const auto [nand, expected, switch1_applets] =
        GENERATE(table<Nand, FirmwareManager::HomeMenu, bool>({
            {Empty, FirmwareManager::HomeMenu::Missing, false},
            {Garbage, FirmwareManager::HomeMenu::Unreadable, false},
            {Switch2Only, FirmwareManager::HomeMenu::Switch2, false},
            {Switch1Only, FirmwareManager::HomeMenu::Switch1, true},
            {Both, FirmwareManager::HomeMenu::Switch2, true},
            {Switch2UnreadableWithSwitch1, FirmwareManager::HomeMenu::Switch1, true},
            {Switch2Format, FirmwareManager::HomeMenu::Switch2Format, false},
            {GarbageWithSwitch2Format, FirmwareManager::HomeMenu::Switch2Format, false},
            {Switch1WithSwitch2Format, FirmwareManager::HomeMenu::Switch1, true},
        }));
    ScopedSystemTestContext environment;
    const auto registered = SystemRegistered();
    const auto write_switch2_nca = [&registered](const char* name) {
        const auto header = Switch2Header();
        std::ofstream{registered / name, std::ios::binary}.write(
            reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    };
    if (nand == Garbage || nand == GarbageWithSwitch2Format) {
        std::ofstream{registered / "000102030405060708090a0b0c0d0e0f.nca", std::ios::binary}
            << std::string(0xC00, '\xA5');
    }
    if (nand == Switch2Format) {
        write_switch2_nca("000102030405060708090a0b0c0d0e0f.nca");
    }
    if (nand == Switch2Format || nand == GarbageWithSwitch2Format ||
        nand == Switch1WithSwitch2Format) {
        write_switch2_nca("101112131415161718191a1b1c1d1e1f.cnmt.nca");
    }
    if (nand == Switch2Only || nand == Both) {
        InstallHomeMenu(registered, Switch2, true);
    }
    if (nand == Switch2UnreadableWithSwitch1) {
        InstallHomeMenu(registered, Switch2, false);
    }
    if (nand == Switch1Only || nand == Both || nand == Switch2UnreadableWithSwitch1 ||
        nand == Switch1WithSwitch2Format) {
        InstallHomeMenu(registered, Switch1, true);
    }
    Core::System system;
    LoadNand(system);

    INFO("NAND " << int(nand));
    CHECK(FirmwareManager::FindHomeMenu(system) == expected);
    CHECK(FirmwareManager::CheckFirmwarePresence(system) == switch1_applets);
}

TEST_CASE("Home Menu state is read again after a content refresh", "[home-menu]") {
    ScopedSystemTestContext environment;
    const auto registered = SystemRegistered();
    InstallHomeMenu(registered, Switch1, true);
    Core::System system;
    LoadNand(system);
    REQUIRE(FirmwareManager::FindHomeMenu(system) == FirmwareManager::HomeMenu::Switch1);

    InstallHomeMenu(registered, Switch2, true);
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());

    CHECK(FirmwareManager::FindHomeMenu(system) == FirmwareManager::HomeMenu::Switch2);
}

TEST_CASE("NCA opens a section only when it is used", "[core][file_sys][nca_header_key]") {
    constexpr u32 LogoSector = 0x1006;
    const auto exefs = MakePartition({{"main", std::vector<u8>(0x10)}, {"main.npdm", {}}});
    const auto logo =
        MakePartition({{"NintendoLogo.png", std::vector<u8>(0x10)}, {"StartupMovie.gif", {}}});

    NcaHeader header{};
    header.magic = NcaHeader::MagicDecrypted;
    header.content_type = NcaHeader::ContentType::Program;
    header.sdk_addon_version = 0x000C0000;
    header.fs_info[0].start_sector = 6;
    header.fs_info[0].end_sector = 0x26;
    header.fs_info[1].start_sector = LogoSector;
    header.fs_info[1].end_sector = LogoSector + 0x20;
    std::vector<u8> bytes(std::size_t{LogoSector + 0x20} * 0x200);
    std::memcpy(bytes.data(), &header, sizeof(header));

    const auto place_section = [&](std::size_t index, u32 start_sector, const std::vector<u8>& pfs) {
        NcaFsHeader fs{};
        fs.version = 2;
        fs.fs_type = NcaFsHeader::FsType::PartitionFs;
        fs.hash_type = NcaFsHeader::HashType::HierarchicalSha256Hash;
        fs.encryption_type = NcaFsHeader::EncryptionType::None;
        auto& sha = fs.hash_data.hierarchical_sha256_data;
        sha.hash_block_size = 0x1000;
        sha.hash_layer_count = 2;
        sha.hash_layer_region[0].size = 0x20;
        sha.hash_layer_region[1].offset = 0x1000;
        sha.hash_layer_region[1].size = pfs.size();
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(fs), &fs, sizeof(fs));
        std::copy(pfs.begin(), pfs.end(),
                  bytes.begin() + std::size_t{start_sector} * 0x200 + 0x1000);
    };
    place_section(0, 6, exefs);
    place_section(1, LogoSector, logo);

    class FarthestRead final : public VectorVfsFile {
    public:
        explicit FarthestRead(std::vector<u8> data) : VectorVfsFile(std::move(data), "test.nca") {}
        std::size_t Read(u8* out, std::size_t size, std::size_t offset) const override {
            farthest = std::max(farthest, offset + size);
            return VectorVfsFile::Read(out, size, offset);
        }
        mutable std::size_t farthest{};
    };
    const auto file = std::make_shared<FarthestRead>(std::move(bytes));
    const NCA nca{file};
    REQUIRE(nca.GetStatus() == Loader::ResultStatus::Success);
    REQUIRE(nca.GetExeFS() != nullptr);
    CHECK(nca.GetExeFS()->GetFile("main.npdm") != nullptr);
    CHECK(file->farthest <= std::size_t{LogoSector} * 0x200);

    REQUIRE(nca.GetLogoPartition() != nullptr);
    CHECK(nca.GetLogoPartition()->GetFile("NintendoLogo.png") != nullptr);
    CHECK(file->farthest > std::size_t{LogoSector} * 0x200);
    CHECK(nca.GetSubdirectories().size() == 2);
    CHECK(nca.GetFiles().empty());
    CHECK(nca.GetRomFS() == nullptr);
}

TEST_CASE("nvdbg:d is registered from installed firmware 10 on", "[core][nvdrv_firmware]") {
    const auto [major, expected] = GENERATE(table<u8, bool>({{9, false}, {10, true}}));
    ScopedSystemTestContext environment;
    InstallSystemVersion(SystemRegistered(), Switch2, VersionArchive::Valid, major);
    std::atomic<bool> nvdbg_registered{false};
    Core::TestSeam::SetHandler([&nvdbg_registered](const std::string& point) {
        if (point == "register:nvdbg:d") {
            nvdbg_registered = true;
        }
    });
    SCOPE_EXIT {
        Core::TestSeam::SetHandler(nullptr);
    };
    const auto previous_renderer = Settings::values.renderer_backend.GetValue();
    const auto previous_sink = Settings::values.sink_id.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);
    Settings::values.sink_id.SetValue(Settings::AudioEngine::Null);
    SCOPE_EXIT {
        Settings::values.renderer_backend.SetValue(previous_renderer);
        Settings::values.sink_id.SetValue(previous_sink);
    };
    ManualContentProvider manual;
    Core::System system;
    system.Initialize();
    system.SetContentProvider(std::make_unique<ContentProviderUnion>());
    LoadNand(system);
    system.RegisterContentProvider(ContentProviderUnionSlot::FrontendManual, &manual);
    HeadlessWindow window;
    Service::AM::FrontendAppletParameters params{.applet_id = Service::AM::AppletId::Application};
    REQUIRE(system.Load(window, std::string(ORCHID_NX_FIXTURE_DIR) + "/home_menu_native_extras.nx",
                        params) == Core::SystemResultStatus::Success);
    system.GetAppletManager().CreateAndInsertByFrontendAppletParameters(nullptr, params);
    system.ShutdownMainProcess();

    INFO("installed firmware major " << int(major));
    CHECK(nvdbg_registered == expected);
}
