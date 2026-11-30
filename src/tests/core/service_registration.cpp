// SPDX-FileCopyrightText: Copyright 2026 Orchid contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <memory>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/kernel/k_server_port.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/server_manager.h"
#include "core/hle/service/sm/sm.h"
#include "tests/core/system_test_context.h"

namespace {

class KernelTestContext {
public:
    KernelTestContext() {
        system.Initialize();
        REQUIRE(Kernel::KThread::InitializeDummyThread(system, &bootstrap, nullptr).IsSuccess());
        kernel.SetCurrentEmuThread(&bootstrap);
        kernel.Initialize();
    }

    ~KernelTestContext() {
        system.CoreTiming().ClearPendingEvents();
        kernel.Shutdown();
        kernel.SetCurrentEmuThread(nullptr);
        kernel.UnregisterKernelObject(&bootstrap);
    }

    ScopedSystemTestContext test_context;
    Core::System system;
    Kernel::KernelCore& kernel{system.Kernel()};
    Kernel::KThread bootstrap{kernel};
};

}

TEST_CASE("Services: a server manager refused after CloseServices is destroyed without waiting",
          "[service][service_registration]") {
    KernelTestContext context;

    { Service::ServerManager never_run{context.system}; }

    context.kernel.CloseServices();
    auto refused = std::make_unique<Service::ServerManager>(context.system);
    Service::ServerManager::RunServer(std::move(refused));
    CHECK(refused != nullptr);
    refused.reset();
}

TEST_CASE("Services: a blocking GetService on a host thread wakes on registration and on Close",
          "[service][service_registration]") {
    KernelTestContext context;
    Service::SM::ServiceManager service_manager{context.kernel};

    int factory_calls = 0;
    bool found = false;
    {
        std::jthread waiter = context.kernel.RunOnHostCoreProcess("registration-test", [&] {
            service_manager.GetService<Service::SessionRequestHandler>("late", true);
            found = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        Kernel::KServerPort* server_port{};
        REQUIRE(service_manager
                    .RegisterService(&server_port, "late", 1,
                                     [&]() -> Service::SessionRequestHandlerPtr {
                                         ++factory_calls;
                                         return nullptr;
                                     })
                    .IsSuccess());
        server_port->Close(context.kernel);
    }
    CHECK(found);
    CHECK(factory_calls == 1);

    bool closed = false;
    {
        std::jthread waiter = context.kernel.RunOnHostCoreProcess("registration-test", [&] {
            try {
                service_manager.GetService<Service::SessionRequestHandler>("missing", true);
            } catch (const Service::SM::ServiceManagerClosed&) {
                closed = true;
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        service_manager.Close();
    }
    CHECK(closed);
}
