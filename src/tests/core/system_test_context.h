// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef __linux__
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "common/fs/path_util.h"
#include "common/settings.h"

class ScopedSystemTestContext {
public:
    ScopedSystemTestContext() {
        if (!std::filesystem::create_directory(directory)) {
            throw std::runtime_error("Cannot create isolated System test directory");
        }
        Common::FS::SetEdenPath(Common::FS::EdenPath::NANDDir, directory);
        Settings::values.memory_layout_mode.SetValue(Settings::MemoryLayout::Memory_4Gb);
        Settings::values.use_multi_core.SetValue(false);
    }

    ~ScopedSystemTestContext() {
        Common::FS::SetEdenPath(Common::FS::EdenPath::NANDDir, previous_nand);
        Settings::values.current_user = previous_user;
        Settings::values.memory_layout_mode.SetValue(previous_memory);
        Settings::values.use_multi_core.SetValue(previous_multicore);
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }

    ScopedSystemTestContext(const ScopedSystemTestContext&) = delete;
    ScopedSystemTestContext& operator=(const ScopedSystemTestContext&) = delete;

private:
    const std::filesystem::path previous_nand =
        Common::FS::GetEdenPath(Common::FS::EdenPath::NANDDir);
    const s32 previous_user = Settings::values.current_user.GetValue();
    const Settings::MemoryLayout previous_memory = Settings::values.memory_layout_mode.GetValue();
    const bool previous_multicore = Settings::values.use_multi_core.GetValue();
    const std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("orchid-system-test-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
};

class HangWatchdog {
public:
    HangWatchdog(std::chrono::seconds limit, const char* failure,
                 std::function<std::string()> describe_state = {})
        : thread{[limit, failure, describe = std::move(describe_state)](std::stop_token stop) {
              std::mutex mutex;
              std::condition_variable_any wake;
              std::unique_lock lock{mutex};
              wake.wait_for(lock, stop, limit, [] { return false; });
              if (!stop.stop_requested()) {
                  std::fprintf(stderr, "FAILED: %s\n", failure);
                  if (describe) {
                      std::fprintf(stderr, "%s\n", describe().c_str());
                  }
                  std::fflush(stderr);
                  DumpAllThreads();
                  std::abort();
              }
          }} {}

private:
    static void DumpAllThreads() {
#ifdef __linux__
        if (std::getenv("ORCHID_HANG_WATCHDOG_GDB") == nullptr) {
            return;
        }
        prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
        const std::string pid = std::to_string(getpid());
        const pid_t debugger = fork();
        if (debugger == 0) {
            dup2(STDERR_FILENO, STDOUT_FILENO);
            execlp("gdb", "gdb", "-nx", "-batch", "-p", pid.c_str(), "-ex", "set pagination off",
                   "-ex", "thread apply all bt 40", static_cast<char*>(nullptr));
            _exit(127);
        }
        if (debugger > 0) {
            waitpid(debugger, nullptr, 0);
        }
#endif
    }

    std::jthread thread;
};
