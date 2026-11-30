// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "firmware_manager.h"
#include <algorithm>
#include <filesystem>
#include <common/fs/fs_paths.h>

#include "common/fs/fs.h"
#include "common/fs/path_util.h"

#include "common/logging.h"

#include "core/crypto/key_manager.h"
#include "frontend_common/content_manager.h"

#ifdef __ANDROID__
#include <jni.h>
#include <common/android/id_cache.h>
#include <common/android/android_common.h>
#endif

FirmwareManager::KeyInstallResult
FirmwareManager::InstallKeys(std::string location, std::string extension) {
    LOG_INFO(Frontend, "Installing key files from {}", location);

    const auto keys_dir = Common::FS::GetEdenPath(Common::FS::EdenPath::KeysDir);

#ifdef __ANDROID__
    JNIEnv *env = Common::Android::GetEnvForThread();

    jstring jsrc = Common::Android::ToJString(env, location);

    jclass native = Common::Android::GetNativeLibraryClass();
    jmethodID getExtension = Common::Android::GetFileExtension();

    jstring jext = static_cast<jstring>(env->CallStaticObjectMethod(
        native,
        getExtension,
        jsrc
    ));

    std::string ext = Common::Android::GetJString(env, jext);

    if (ext != extension) {
        return ErrorWrongFilename;
    }

    jmethodID copyToStorage = Common::Android::GetCopyToStorage();
    jstring jdest = Common::Android::ToJString(env, keys_dir.string() + "/");

    jboolean copyResult = env->CallStaticBooleanMethod(
        native,
        copyToStorage,
        jsrc,
        jdest
    );

    if (!copyResult) {
        return ErrorFailedCopy;
    }
#else
    if (!location.ends_with(extension)) {
        return ErrorWrongFilename;
    }

    bool prod_keys_found = false;

    const std::filesystem::path prod_key_path = location;
    const std::filesystem::path key_source_path = prod_key_path.parent_path();

    if (!Common::FS::IsDir(key_source_path)) {
        return InvalidDir;
    }

    std::vector<std::filesystem::path> source_key_files;

    if (Common::FS::Exists(prod_key_path)) {
        prod_keys_found = true;
        source_key_files.emplace_back(prod_key_path);
    }

    if (Common::FS::Exists(key_source_path / "title.keys")) {
        source_key_files.emplace_back(key_source_path / "title.keys");
    }

    if (Common::FS::Exists(key_source_path / "key_retail.bin")) {
        source_key_files.emplace_back(key_source_path / "key_retail.bin");
    }

    if (source_key_files.empty() || !prod_keys_found) {
        return ErrorWrongFilename;
    }

    for (const auto &key_file : source_key_files) {
        std::filesystem::path destination_key_file = keys_dir / key_file.filename();
        if (!std::filesystem::copy_file(key_file,
                                        destination_key_file,
                                        std::filesystem::copy_options::overwrite_existing)) {
            LOG_ERROR(Frontend,
                      "Failed to copy file {} to {}",
                      key_file.string(),
                      destination_key_file.string());
            return ErrorFailedCopy;
        }
    }
#endif

    // Reinitialize the key manager
    Core::Crypto::KeyManager::Instance().ReloadKeys();

    if (ContentManager::AreKeysPresent()) {
        return Success;
    }

    // Let the frontend handle everything else
    return ErrorFailedInit;
}

std::size_t FirmwareManager::CountSwitch2Ncas(const std::vector<FileSys::VirtualFile>& files) {
    return std::ranges::count_if(files, [](const FileSys::VirtualFile& file) {
        return FileSys::NCA{file}.GetStatus() == Loader::ResultStatus::ErrorSwitch2NcaFormat;
    });
}

FirmwareManager::HomeMenu FirmwareManager::FindHomeMenu(Core::System &system) {
    auto& fsc = system.GetFileSystemController();
    const auto* bis_system = fsc.GetSystemNANDContents();
    const auto readable = [bis_system](Service::AM::AppletProgramId id) {
        const auto nca =
            bis_system ? bis_system->GetEntry(u64(id), FileSys::ContentRecordType::Program)
                       : nullptr;
        return nca && nca->GetStatus() == Loader::ResultStatus::Success;
    };
    if (readable(Service::AM::AppletProgramId::QLaunchNx2)) {
        return HomeMenu::Switch2;
    }
    if (readable(Service::AM::AppletProgramId::QLaunch)) {
        return HomeMenu::Switch1;
    }
    const auto contents = fsc.GetSystemNANDContentDirectory();
    const auto registered = contents ? contents->GetSubdirectory("registered") : nullptr;
    if (!registered) {
        return HomeMenu::Missing;
    }
    const auto files = registered->GetFiles();
    if (const auto switch2_ncas = CountSwitch2Ncas(files); switch2_ncas != 0) {
        LOG_WARNING(Frontend, "System NAND holds {} Switch 2 (NHR0) NCA files, not supported yet",
                    switch2_ncas);
        return HomeMenu::Switch2Format;
    }
    const bool has_files = !files.empty() || !registered->GetSubdirectories().empty();
    return has_files ? HomeMenu::Unreadable : HomeMenu::Missing;
}

FirmwareManager::FirmwareCheckResult FirmwareManager::VerifyFirmware(Core::System &system) {
    if (!CheckFirmwarePresence(system)) {
        return ErrorFirmwareMissing;
    } else {
        const auto pair = GetFirmwareVersion(system);
        const auto result = pair.second;

        if (result.IsError()) {
            LOG_INFO(Frontend, "Unable to read firmware");
            return ErrorFirmwareCorrupted;
        }
    }

    return FirmwareGood;
}
