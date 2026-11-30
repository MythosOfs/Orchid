// SPDX-FileCopyrightText: Copyright 2026 Orchid contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <optional>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/server_manager.h"
#include "tests/core/system_test_context.h"

TEST_CASE("Services: registration after CloseServices skips the service manager until the next "
          "kernel start",
          "[service][service_registration]") {
    ScopedSystemTestContext test_context;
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
    REQUIRE_FALSE(system.HasServiceManager());

    int registrations = 0;
    CHECK(kernel.RegisterWhileServicesOpen([&] { ++registrations; }));
    CHECK(registrations == 1);

    {
        std::optional<std::jthread> server_thread;
        Service::ServerManager server{system};
        server_thread.emplace(
            kernel.RunOnHostCoreProcess("registration-test", [&] { server.LoopProcess(); }));

        kernel.CloseServices();
        CHECK_FALSE(kernel.RegisterWhileServicesOpen([&] { ++registrations; }));
        CHECK(registrations == 1);
        CHECK(server
                  .RegisterNamedService(
                      "late", []() -> Service::SessionRequestHandlerPtr { return nullptr; })
                  .IsSuccess());
    }

    system.CoreTiming().ClearPendingEvents();
    kernel.Shutdown();
    kernel.Initialize();
    CHECK(kernel.RegisterWhileServicesOpen([&] { ++registrations; }));
    CHECK(registrations == 2);
}
