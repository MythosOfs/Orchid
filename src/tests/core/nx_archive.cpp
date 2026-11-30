// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/file_sys/romfs_factory.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/os/process.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/hle/service/filesystem/romfs_controller.h"
#include "core/loader/loader.h"
#include "core/loader/nx.h"
#include "core/test_seam.h"
#include "tests/core/system_test_context.h"

namespace {

constexpr u64 ApplicationId = 0x0100123456780000;
constexpr std::size_t BigSize = (std::size_t{17} << 20) + 12345;
constexpr std::size_t RandomSize = 160 * 1024 + 77;

FileSys::VirtualFile OpenFixture(std::string_view name) {
    static const auto filesystem = std::make_shared<FileSys::RealVfsFilesystem>();
    return filesystem->OpenFile(std::string(ORCHID_NX_FIXTURE_DIR) + "/" + std::string(name),
                                FileSys::OpenMode::Read);
}

/// The fixture generator's xorshift64 byte stream (see nx_fixtures/README.md).
std::vector<u8> Xorshift(u64 x, std::size_t count) {
    std::vector<u8> out(count);
    for (auto& byte : out) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        byte = static_cast<u8>(x >> 32);
    }
    return out;
}

std::vector<u8> Expected(std::string_view file, std::size_t offset, std::size_t length) {
    static const auto period = Xorshift(0x9e3779b97f4a7c15, 1021);
    static const auto random = Xorshift(0x2545f4914f6cdd1d, RandomSize);
    std::vector<u8> out(length);
    for (std::size_t i = 0; i < length; ++i) {
        out[i] = file == "big.bin" ? period[(offset + i) % period.size()] : random[offset + i];
    }
    return out;
}

std::string ReadText(const FileSys::VirtualFile& file) {
    REQUIRE(file != nullptr);
    const auto bytes = file->ReadAllBytes();
    return std::string(bytes.begin(), bytes.end());
}

constexpr std::string_view ValidFixtures[] = {
    "minimal_valid.nx",
    "nested_vfs.nx",
    "zstd_single.nx",
    "shared_snapshots.nx",
    "deleted_between_versions.nx",
    "multiple_programs.nx",
    "jpeg_icon.nx",
    "localized_metadata_icons.nx",
    "dlc_with_program.nx",
    "empty_files.nx",
    "lost_header_page_0.nx",
    "appended_generation.nx",
    "interrupted_commit.nx",
};

constexpr std::string_view InvalidFixtures[] = {
    "corrupted_manifest.nx",
    "corrupted_hot_index.nx",
    "cyclic_directory.nx",
    "repeated_directory.nx",
    "repeated_file.nx",
    "invalid_path.nx",
    "truncated_archive.nx",
    "truncated_header_area.nx",
    "damaged_both_slots.nx",
    "unknown_mandatory_feature.nx",
    "slot_generation_conflict.nx",
};

class HeadlessWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<Core::Frontend::GraphicsContext>();
    }
    bool IsShown() const override {
        return true;
    }
};

} // Anonymous namespace

TEST_CASE("NX: archives are identified by either header slot", "[core][nx]") {
    CHECK(Loader::IdentifyFile(OpenFixture("lichii_synthetic.nx")) == Loader::FileType::NX);
    CHECK(Loader::AppLoader_NX::IdentifyType(OpenFixture("lost_header_page_0.nx")) ==
          Loader::FileType::NX);
    CHECK(Loader::GuessFromFilename("Game.NX") == Loader::FileType::NX);
    const auto zeros = std::make_shared<FileSys::VectorVfsFile>(std::vector<u8>(8192), "x.nx");
    CHECK(Loader::AppLoader_NX::IdentifyType(zeros) == Loader::FileType::Error);
}

TEST_CASE("NX: catalog-only queries", "[core][nx]") {
    const auto file = OpenFixture("lichii_synthetic.nx");
    CHECK(Loader::AppLoader_NX::IsBootable(file));
    CHECK(Loader::IsBootableGameContainer(file, Loader::FileType::NX));
    CHECK(Loader::AppLoader_NX::ReadPlatform(file, 0) == 2);
    CHECK(Loader::AppLoader_NX::ReadPlatform(file, ApplicationId) == 2);
    // Header and Catalog only: Manifest damage is found when the loader mounts the archive.
    for (const auto name : {"damaged_both_slots.nx", "truncated_header_area.nx", "invalid_offsets.nx"}) {
        INFO(name);
        CHECK_FALSE(Loader::AppLoader_NX::IsBootable(OpenFixture(name)));
    }
}

TEST_CASE("NX: tree snapshot loads the newest update", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    auto loader = Loader::GetLoader(system, OpenFixture("lichii_synthetic.nx"));
    REQUIRE(loader != nullptr);
    REQUIRE(loader->GetFileType() == Loader::FileType::NX);
    u64 program_id{};
    REQUIRE(loader->ReadProgramId(program_id) == Loader::ResultStatus::Success);
    CHECK(program_id == ApplicationId);
    std::string title;
    REQUIRE(loader->ReadTitle(title) == Loader::ResultStatus::Success);
    CHECK(title == "Synthetic Game");
    FileSys::NACP nacp;
    REQUIRE(loader->ReadControlData(nacp) == Loader::ResultStatus::Success);
    CHECK(nacp.GetApplicationName() == "Synthetic Game");
    CHECK_FALSE(loader->IsRomFSUpdatable());

    FileSys::VirtualFile romfs;
    REQUIRE(loader->ReadRomFS(romfs) == Loader::ResultStatus::Success);
    const auto tree = FileSys::ExtractRomFS(romfs);
    REQUIRE(tree != nullptr);
    CHECK(ReadText(tree->GetFile("shadowed.bin")) == "update version");
    CHECK(ReadText(tree->GetFile("added.bin")) == "new in the update");
    CHECK(ReadText(tree->GetFile("common.bin")) == "base common data");
    const auto deep = tree->GetFileRelative("sub/deep.bin");
    REQUIRE(deep != nullptr);
    CHECK(deep->ReadAllBytes() == std::vector<u8>(5000, 7));
}

TEST_CASE("NX: reads span blocks, codecs and the reader's read limit", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    // Through the VFS (no host path) and through the pinned host file.
    const auto real = OpenFixture("lichii_synthetic.nx");
    for (const auto& file :
         {real, FileSys::VirtualFile{std::make_shared<FileSys::VectorVfsFile>(real->ReadAllBytes())}}) {
        Loader::AppLoader_NX loader{system, file};
        FileSys::VirtualFile romfs;
        REQUIRE(loader.ReadRomFS(romfs) == Loader::ResultStatus::Success);
        const auto tree = FileSys::ExtractRomFS(romfs);
        REQUIRE(tree != nullptr);
        const auto big = tree->GetFile("big.bin");
        const auto random = tree->GetFile("random.bin");
        REQUIRE(big != nullptr);
        REQUIRE(random != nullptr);
        REQUIRE(big->GetSize() == BigSize);
        REQUIRE(random->GetSize() == RandomSize);
        CHECK(big->ReadAllBytes() == Expected("big.bin", 0, BigSize));
        CHECK(random->ReadAllBytes() == Expected("random.bin", 0, RandomSize));

        std::mt19937_64 rng{1234};
        for (int i = 0; i < 100; ++i) {
            const auto& target = (i % 2) ? big : random;
            const std::size_t offset = rng() % target->GetSize();
            const std::size_t length =
                std::min<std::size_t>(rng() % (3 << 20), target->GetSize() - offset);
            std::vector<u8> out(length);
            REQUIRE(target->Read(out.data(), length, offset) == length);
            REQUIRE(out == Expected(target->GetName(), offset, length));
        }

        std::atomic<int> mismatches{0};
        std::vector<std::thread> threads;
        for (unsigned t = 0; t < 8; ++t) {
            threads.emplace_back([&, t] {
                std::mt19937_64 thread_rng{t};
                for (int i = 0; i < 25; ++i) {
                    const auto& target = (t + i) % 2 ? big : random;
                    const std::size_t offset = thread_rng() % target->GetSize();
                    const std::size_t length = std::min<std::size_t>(
                        thread_rng() % (1 << 21), target->GetSize() - offset);
                    std::vector<u8> out(length);
                    if (target->Read(out.data(), length, offset) != length ||
                        out != Expected(target->GetName(), offset, length)) {
                        ++mismatches;
                    }
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        CHECK(mismatches == 0);
    }
}

TEST_CASE("NX: upstream conformance fixtures", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    for (const auto name : InvalidFixtures) {
        INFO(name);
        Loader::AppLoader_NX loader{system, OpenFixture(name)};
        u64 program_id{};
        CHECK(loader.ReadProgramId(program_id) != Loader::ResultStatus::Success);
    }
    for (const auto name : ValidFixtures) {
        INFO(name);
        Loader::AppLoader_NX loader{system, OpenFixture(name)};
        std::vector<u8> icon;
        std::string title;
        loader.ReadIcon(icon);
        loader.ReadTitle(title);
        FileSys::VirtualFile romfs;
        loader.ReadRomFS(romfs);
        Loader::AppLoader::Modules modules;
        loader.ReadNSOModules(modules);
        CHECK(loader.VerifyIntegrity({}) == Loader::ResultStatus::Success);
    }
    Loader::AppLoader_NX corrupted{system, OpenFixture("corrupted_block_payload.nx")};
    CHECK(corrupted.VerifyIntegrity({}) == Loader::ResultStatus::ErrorIntegrityVerificationFailed);
}

TEST_CASE("NX: the program index selects a secondary program", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    constexpr u64 Main = 0x0100000000000001;
    for (const auto& [index, expected] :
         {std::pair<std::size_t, u64>{0, Main}, std::pair<std::size_t, u64>{1, Main + 1}}) {
        INFO(index);
        Loader::AppLoader_NX loader{system, OpenFixture("multiple_programs.nx"), Main, index};
        u64 program_id{};
        REQUIRE(loader.ReadProgramId(program_id) == Loader::ResultStatus::Success);
        CHECK(program_id == expected);
    }
}

TEST_CASE("NX: a fresh System has an empty content provider", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    CHECK_FALSE(system.GetContentProvider().HasEntry(ApplicationId,
                                                     FileSys::ContentRecordType::Program));
    CHECK_FALSE(system.GetContentProviderUnion().HasEntry(ApplicationId,
                                                          FileSys::ContentRecordType::Program));
}

TEST_CASE("NX: a manual content provider swaps its entries with another", "[core][nx]") {
    FileSys::ManualContentProvider kept;
    FileSys::ManualContentProvider scanned;
    kept.AddEntryWithVersion(FileSys::TitleType::Update, FileSys::ContentRecordType::Program,
                             ApplicationId, 131072, "2.0.0",
                             std::make_shared<FileSys::VectorVfsFile>(std::vector<u8>{1}, "u.nca"));
    kept.SwapEntries(scanned);
    CHECK_FALSE(kept.HasEntry(ApplicationId, FileSys::ContentRecordType::Program));
    CHECK(kept.ListUpdateVersions(ApplicationId).empty());
    CHECK(scanned.HasEntry(ApplicationId, FileSys::ContentRecordType::Program));
    CHECK(scanned.ListUpdateVersions(ApplicationId).size() == 1);
    kept.SwapEntries(scanned);
    CHECK(kept.HasEntry(ApplicationId, FileSys::ContentRecordType::Program));
    CHECK(kept.ListUpdateVersions(ApplicationId).size() == 1);
    CHECK_FALSE(scanned.HasEntry(ApplicationId, FileSys::ContentRecordType::Program));
    CHECK(scanned.ListUpdateVersions(ApplicationId).empty());
}

TEST_CASE("NX: a standalone update shows its version and can be disabled", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    const auto display_version = [&] {
        Loader::AppLoader_NX loader{system, OpenFixture("standalone_update.nx")};
        std::string version;
        REQUIRE(loader.ReadDisplayVersion(version) == Loader::ResultStatus::Success);
        return version;
    };
    // Added from a bare update folder: no display version, no base dependency.
    CHECK(display_version() == "v131072");
    Settings::values.disabled_addons[ApplicationId] = {"Update@131072"};
    const auto without = display_version();
    Settings::values.disabled_addons.erase(ApplicationId);
    CHECK(without != "v131072");
}

TEST_CASE("NX: the selected native update supplies the executable and its content",
          "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    constexpr u64 id = 0x0400ABCD00060000;
    for (const auto& [disabled, stack, version] :
         {std::tuple{std::vector<std::string>{}, 0x6000u, 131072u},
          std::tuple{std::vector<std::string>{"EmbeddedUpdate@131072"}, 0x5000u, 65536u}}) {
        Settings::values.disabled_addons[id] = disabled;
        Loader::AppLoader_NX loader{system, OpenFixture("native_updates.nx")};
        FileSys::ProgramMetadata metadata;
        REQUIRE(loader.ReadProgramMetadata(metadata) == Loader::ResultStatus::Success);
        CHECK(metadata.GetMainThreadStackSize() == stack);
        const auto rows = loader.ReadEmbeddedPatches();
        REQUIRE(rows.size() == 2);
        for (const auto& row : rows) {
            CHECK(row.enabled == (row.numeric_version == version));
            CHECK_FALSE(row.required_for_start);
        }
    }
    Settings::values.disabled_addons.erase(id);
}

TEST_CASE("NX: only the selected native update is published as content", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    constexpr u64 id = 0x0400ABCD00050000;
    const auto update_id = FileSys::GetUpdateTitleID(id);
    for (const bool disabled : {false, true}) {
        Settings::values.disabled_addons[id] =
            disabled ? std::vector<std::string>{"EmbeddedUpdate@65536"} : std::vector<std::string>{};
        Loader::AppLoader_NX loader{system, OpenFixture("home_menu_native_extras.nx")};
        FileSys::ManualContentProvider provider;
        loader.RegisterContent(provider);
        CHECK((provider.GetEntryRaw(update_id, FileSys::ContentRecordType::Meta) == nullptr) ==
              disabled);
    }
    Settings::values.disabled_addons.erase(id);
}

TEST_CASE("NX: only a sole update without a base is required to start", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    Loader::AppLoader_NX sole{system, OpenFixture("standalone_only.nx")};
    const auto sole_rows = sole.ReadEmbeddedPatches();
    REQUIRE(sole_rows.size() == 1);
    CHECK(sole_rows.front().required_for_start);
    Loader::AppLoader_NX layered{system, OpenFixture("standalone_update.nx")};
    const auto layered_rows = layered.ReadEmbeddedPatches();
    REQUIRE(layered_rows.size() == 2);
    CHECK(std::ranges::none_of(layered_rows, &FileSys::Patch::required_for_start));
    Loader::AppLoader_NX secondary{system, OpenFixture("two_programs_sole_update.nx"),
                                   0x0400ABCD00060000, 1};
    u64 secondary_id{};
    REQUIRE(secondary.ReadProgramId(secondary_id) == Loader::ResultStatus::Success);
    CHECK(secondary_id == 0x0400ABCD00060001);
    const auto secondary_rows = secondary.ReadEmbeddedPatches();
    REQUIRE(secondary_rows.size() == 1);
    CHECK(secondary_rows.front().required_for_start);
}

TEST_CASE("NX: a cold start publishes the native extras to the frontend slot",
          "[core][system-load]") {
    ScopedSystemTestContext environment;
    const auto previous_renderer = Settings::values.renderer_backend.GetValue();
    const auto previous_sink = Settings::values.sink_id.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);
    Settings::values.sink_id.SetValue(Settings::AudioEngine::Null);
    SCOPE_EXIT {
        Settings::values.renderer_backend.SetValue(previous_renderer);
        Settings::values.sink_id.SetValue(previous_sink);
    };
    FileSys::ManualContentProvider manual;
    Core::System system;
    system.Initialize();
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
    system.RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual, &manual);
    HeadlessWindow window;
    Service::AM::FrontendAppletParameters params{.applet_id = Service::AM::AppletId::Application};
    REQUIRE(system.Load(window, std::string(ORCHID_NX_FIXTURE_DIR) + "/home_menu_native_extras.nx",
                        params) == Core::SystemResultStatus::Success);
    SCOPE_EXIT {
        system.GetAppletManager().CreateAndInsertByFrontendAppletParameters(nullptr, params);
        system.ShutdownMainProcess();
    };
    CHECK(manual.HasEntry(FileSys::GetUpdateTitleID(0x0400ABCD00050000),
                           FileSys::ContentRecordType::Meta));
}

namespace {

class HostServiceThreadProbe {
public:
    HostServiceThreadProbe(std::string hold_point, std::string release_point,
                           std::string held_thread, bool start_after_join)
        : hold{std::move(hold_point)}, release{std::move(release_point)},
          thread_start{"host-thread:" + held_thread},
          thread_exit{"host-thread-exit:" + std::move(held_thread)},
          start_after_join{start_after_join} {
        Core::TestSeam::SetHandler([this](const std::string& point) { Reach(point); });
    }

    ~HostServiceThreadProbe() {
        Core::TestSeam::SetHandler(nullptr);
    }

    HostServiceThreadProbe(const HostServiceThreadProbe&) = delete;
    HostServiceThreadProbe& operator=(const HostServiceThreadProbe&) = delete;

    bool Held() const {
        std::scoped_lock lock{mutex};
        return hold_index.has_value();
    }

    std::string Describe() const {
        std::unique_lock lock{mutex, std::try_to_lock};
        if (!lock) {
            return "probe: mutex busy";
        }
        std::string text = "probe: hold " + hold + (hold_index ? " reached" : " not reached") +
                           ", release " + release + ", waiting for " + thread_exit + ", " +
                           std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - last_point)
                                              .count()) +
                           " ms since the last point; points:";
        for (const auto& point : points) {
            text += " " + point;
        }
        return text;
    }

    bool HeldThreadExitedBeforeServiceManagerReset() const {
        std::scoped_lock lock{mutex};
        const auto exit = std::ranges::find(points, thread_exit);
        const auto reset = std::ranges::find(points, "shutdown:service-manager-reset");
        return exit != points.end() && exit < reset;
    }

private:
    bool Reached(const std::string& point) const {
        return std::ranges::find(points, point) != points.end();
    }

    bool ReachedSinceHold(const std::string& point) const {
        return std::find(points.begin() + static_cast<std::ptrdiff_t>(*hold_index), points.end(),
                         point) != points.end();
    }

    void Reach(const std::string& point) {
        using namespace std::chrono_literals;
        std::unique_lock lock{mutex};
        points.push_back(point);
        last_point = std::chrono::steady_clock::now();
        changed.notify_all();
        if (start_after_join && point == thread_start) {
            changed.wait_for(lock, 20s, [&] { return Reached(joining); });
            return;
        }
        if (point == hold && !hold_index) {
            hold_index = points.size();
            changed.wait_for(lock, 20s, [&] { return ReachedSinceHold(release) || Reached(joining); });
            return;
        }
        if (hold_index && point == release) {
            changed.wait_for(lock, 2s, [&] { return ReachedSinceHold(thread_exit); });
        }
    }

    static constexpr const char* joining = "shutdown:joining-host-service-threads";
    const std::string hold;
    const std::string release;
    const std::string thread_start;
    const std::string thread_exit;
    const bool start_after_join;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> points;
    std::optional<std::size_t> hold_index;
    std::chrono::steady_clock::time_point last_point = std::chrono::steady_clock::now();
};

void ColdStartAndShutDown(int loads) {
    ScopedSystemTestContext environment;
    const auto previous_renderer = Settings::values.renderer_backend.GetValue();
    const auto previous_sink = Settings::values.sink_id.GetValue();
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);
    Settings::values.sink_id.SetValue(Settings::AudioEngine::Null);
    SCOPE_EXIT {
        Settings::values.renderer_backend.SetValue(previous_renderer);
        Settings::values.sink_id.SetValue(previous_sink);
    };
    FileSys::ManualContentProvider manual;
    Core::System system;
    system.Initialize();
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
    system.RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual, &manual);
    HeadlessWindow window;
    Service::AM::FrontendAppletParameters params{.applet_id = Service::AM::AppletId::Application};
    for (int load = 0; load < loads; ++load) {
        const auto result = system.Load(
            window, std::string(ORCHID_NX_FIXTURE_DIR) + "/home_menu_native_extras.nx", params);
        if (load == 0) {
            REQUIRE(result == Core::SystemResultStatus::Success);
        }
        if (result == Core::SystemResultStatus::Success) {
            system.GetAppletManager().CreateAndInsertByFrontendAppletParameters(nullptr, params);
            system.ShutdownMainProcess();
        }
    }
}

void CheckHeldThreadExitsFirst(std::string hold, std::string release, std::string thread,
                               int loads, bool start_after_join = false) {
    HostServiceThreadProbe probe{std::move(hold), std::move(release), std::move(thread),
                                 start_after_join};
    HangWatchdog watchdog{std::chrono::seconds{5}, "a host service thread was not joined in 5 s",
                          [&probe] { return probe.Describe(); }};
    ColdStartAndShutDown(loads);
    CHECK(probe.Held());
    CHECK(probe.HeldThreadExitedBeforeServiceManagerReset());
}

}

TEST_CASE("Services: audio held before audctl exits before the service manager reset",
          "[core][service_lifetime]") {
    CheckHeldThreadExitsFirst("register:auddev", "shutdown:service-manager-reset", "audio", 1);
}

TEST_CASE("Services: vi held before its container exits before the service manager reset",
          "[core][service_lifetime]") {
    CheckHeldThreadExitsFirst("host-thread:vi", "shutdown:service-manager-reset", "vi", 1);
}

TEST_CASE("Services: nvservices held past the kernel shutdown exits before the service manager "
          "reset",
          "[core][service_lifetime]") {
    CheckHeldThreadExitsFirst("register:nvdrv", "shutdown:kernel-shutdown", "nvservices", 1);
}

TEST_CASE("Services: nvservices held into the next kernel start exits before the service manager "
          "reset",
          "[core][service_lifetime]") {
    CheckHeldThreadExitsFirst("register:nvdrv", "startup:kernel-initialized", "nvservices", 2);
}

TEST_CASE("Services: nvservices that starts after the shutdown join began exits before the "
          "service manager reset",
          "[core][service_lifetime]") {
    CheckHeldThreadExitsFirst("register:nvdrv", "shutdown:kernel-shutdown", "nvservices", 1, true);
}

TEST_CASE("NX: an extracted add-on is listed as add-on content after Load", "[core][nx]") {
    ScopedSystemTestContext environment;
    Core::System system;
    system.Initialize();
    auto& kernel = system.Kernel();
    Kernel::KThread bootstrap{kernel};
    REQUIRE(Kernel::KThread::InitializeDummyThread(system, &bootstrap, nullptr).IsSuccess());
    kernel.SetCurrentEmuThread(&bootstrap);
    kernel.Initialize();
    SCOPE_EXIT {
        system.CoreTiming().ClearPendingEvents();
        kernel.Shutdown();
        kernel.SetCurrentEmuThread(nullptr);
        kernel.UnregisterKernelObject(&bootstrap);
    };
    FileSys::ManualContentProvider provider;
    system.RegisterContentProvider(FileSys::ContentProviderUnionSlot::FrontendManual, &provider);
    Kernel::KProcess process{kernel};
    Kernel::KAutoObject::Create(&process);
    SCOPE_EXIT {
        kernel.UnregisterKernelObject(&process);
    };
    Loader::AppLoader_NX loader{system, OpenFixture("lichii_synthetic.nx")};
    REQUIRE(loader.Load(process, system).first == Loader::ResultStatus::Success);

    // As the AoC service lists add-ons and the FS service opens their data.
    constexpr u64 AddOnId = ApplicationId + 0x1001;
    auto& fs = system.GetFileSystemController();
    SCOPE_EXIT { fs.UnregisterProcess(process.GetProcessId()); };
    REQUIRE(fs.ListProcessBootContent(process.GetProcessId(), FileSys::ContentRecordType::Data) ==
            std::vector<u64>{AddOnId});
    Service::FileSystem::ProgramId program_id{};
    std::shared_ptr<Service::FileSystem::SaveDataController> save;
    std::shared_ptr<Service::FileSystem::RomFsController> romfs_controller;
    REQUIRE(fs.OpenProcess(&program_id, &save, &romfs_controller, process.GetProcessId()).IsSuccess());
    const auto data = romfs_controller->OpenRomFS(AddOnId, FileSys::StorageId::None,
                                                  FileSys::ContentRecordType::Data);
    REQUIRE(data != nullptr);
    const auto romfs = FileSys::ExtractRomFS(data);
    REQUIRE(romfs != nullptr);
    CHECK(ReadText(romfs->GetFile("dlc.bin")) == "dlc");
}
