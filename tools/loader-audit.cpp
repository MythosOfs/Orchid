#include <algorithm>
#include <array>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>

#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include "core/core.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/romfs.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/loader/loader.h"

using nlohmann::json;
namespace {

std::string Sha256(std::span<const u8> bytes) {
  std::array<u8, 32> digest{};
  unsigned size{};
  if (!EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size,
                  EVP_sha256(), nullptr) ||
      size != digest.size()) {
    throw std::runtime_error("SHA-256 failed");
  }
  std::string result;
  for (const auto byte : digest) {
    result += fmt::format("{:02x}", byte);
  }
  return result;
}

void ListFiles(const FileSys::VirtualDir &dir, const std::string &prefix,
               std::map<std::string, u64> &files) {
  for (const auto &file : dir->GetFiles()) {
    files.emplace(prefix + file->GetName(), file->GetSize());
  }
  for (const auto &child : dir->GetSubdirectories()) {
    ListFiles(child, prefix + child->GetName() + "/", files);
  }
}

template <typename System>
auto OpenProgram(System &system, const FileSys::VirtualFile &file,
                 std::optional<size_t> request) {
  const auto index = request.value_or(0);
  if constexpr (requires {
                  Loader::GetLoader(system, file, 0, index, request);
                }) {
    return Loader::GetLoader(system, file, 0, index, request);
  } else {
    return Loader::GetLoader(system, file, 0, index);
  }
}

json Inspect(Core::System &system, const FileSys::VirtualFile &file,
             std::optional<size_t> index) {
  auto loader = OpenProgram(system, file, index);
  if (!loader) {
    return {{"status", "no loader"}};
  }
  u64 id{};
  const auto status = loader->ReadProgramId(id);
  json result = {{"status", static_cast<unsigned>(status)}};
  if (status != Loader::ResultStatus::Success) {
    return result;
  }
  result["id"] = fmt::format("{:016X}", id);
  FileSys::ProgramMetadata metadata;
  if (loader->ReadProgramMetadata(metadata) == Loader::ResultStatus::Success) {
    result["platform"] = metadata.IsSwitch2() ? "native" : "legacy";
    result["npdm_id"] = fmt::format("{:016X}", metadata.GetTitleID());
  }
  FileSys::NACP control;
  if (loader->ReadControlData(control) == Loader::ResultStatus::Success) {
    result["owner"] = fmt::format(
        "{:016X}", static_cast<u64>(control.raw.save_data_owner_id));
    result["nacp"] = Sha256(control.GetRawBytes());
    result["name"] = control.GetApplicationName();
  }
  FileSys::PatchManager manager{id, system.GetFileSystemController(),
                                system.GetContentProvider()};
  auto rows = json::array();
  for (const auto &patch :
       manager.GetPatches(nullptr, loader->ReadEmbeddedPatches())) {
    rows.push_back({patch.name, static_cast<int>(patch.type),
                    patch.numeric_version, patch.version, patch.enabled});
  }
  std::sort(rows.begin(), rows.end());
  result["addons"] = std::move(rows);
  FileSys::VirtualFile rom;
  const auto rom_status = loader->ReadRomFS(rom);
  result["rom_status"] = static_cast<unsigned>(rom_status);
  if (rom_status == Loader::ResultStatus::Success) {
    const auto dir = FileSys::ExtractRomFS(rom);
    if (!dir) {
      throw std::runtime_error("Unable to read RomFS directory");
    }
    std::map<std::string, u64> files;
    ListFiles(dir, "", files);
    const auto manifest = json(files).dump();
    result["files"] = files.size();
    result["manifest"] = Sha256(
        {reinterpret_cast<const u8 *>(manifest.data()), manifest.size()});
  }
  return result;
}

}

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "Usage: orchid-loader-audit ARCHIVE_OR_DUMP\n";
    return 2;
  }
  Core::System system;
  system.Initialize();
  auto vfs = std::make_shared<FileSys::RealVfsFilesystem>();
  const auto file = Core::GetGameFileFromPath(vfs, argv[1]);
  if (!file) {
    std::cerr << "Unable to open " << argv[1] << '\n';
    return 1;
  }
  json result;
  result["fresh"] = Inspect(system, file, std::nullopt);
  for (size_t index : {0, 1, 2}) {
    result[std::to_string(index)] = Inspect(system, file, index);
  }
  std::cout << result.dump() << '\n';
}

#define VMA_IMPLEMENTATION
#include "video_core/vulkan_common/vma.h"
