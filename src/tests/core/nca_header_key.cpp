// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/common_funcs.h"
#include "common/fs/path_util.h"
#include "common/hex_util.h"
#include "core/core.h"
#include "core/crypto/key_manager.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/fssystem/fssystem_nca_header.h"
#include "core/file_sys/nca_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/hle/kernel/k_process.h"
#include "core/loader/loader.h"
#include "core/loader/nsp.h"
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

TEST_CASE("Firmware of either platform counts as installed with its own version", "[home-menu]") {
    const auto [platform, major, minor, micro, display_version] =
        GENERATE(table<u64, u8, u8, u8, std::string>(
            {{0x0400000000000000, 23, 0, 1, "23.0.1"}, {0x0100000000000000, 22, 1, 0, "22.1.0"}}));
    ScopedSystemTestContext environment;
    const auto registered =
        Common::FS::GetEdenPath(Common::FS::EdenPath::NANDDir) / "system/Contents/registered";
    std::filesystem::create_directories(registered);
    Service::Set::FirmwareVersionFormat version{};
    version.major = major;
    version.minor = minor;
    version.micro = micro;
    std::memcpy(version.display_version.data(), display_version.data(), display_version.size());
    std::vector<u8> version_file(sizeof(version));
    std::memcpy(version_file.data(), &version, sizeof(version));
    const auto romfs = CreateRomFS(std::make_shared<VectorVfsDirectory>(
        std::vector<VirtualFile>{std::make_shared<VectorVfsFile>(std::move(version_file), "file")},
        std::vector<VirtualDir>{}));
    InstallSystemTitle(registered, platform | 0x809, TitleType::SystemDataArchive,
                       ContentRecordType::Data, 0x31,
                       MakeNcaWithSection(platform | 0x809, NcaHeader::ContentType::Data,
                                          NcaFsHeader::FsType::RomFs, romfs->ReadAllBytes()));
    InstallSystemTitle(registered, platform | 0x1009, TitleType::SystemProgram,
                       ContentRecordType::Program, 0x32,
                       MakeNca(platform | 0x1009, NcaHeader::ContentType::Program,
                               {{"main", {1}}, {"main.npdm", {2}}}));

    Core::System system;
    system.SetFilesystem(std::make_shared<RealVfsFilesystem>());
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());

    INFO("platform " << std::hex << platform);
    CHECK(FirmwareManager::VerifyFirmware(system) == FirmwareManager::FirmwareGood);
    const auto [firmware, result] = FirmwareManager::GetFirmwareVersion(system);
    REQUIRE(result.IsSuccess());
    CHECK(firmware.major == version.major);
    CHECK(firmware.minor == version.minor);
    CHECK(firmware.micro == version.micro);
    CHECK(std::string(firmware.display_version.data()) == display_version);
}
