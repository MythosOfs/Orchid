// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>
#include <string>
#include <thread>
#ifdef __linux__
#include <sys/resource.h>
#endif

#include <boost/asio.hpp>
#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include "common/scope_exit.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/debugger/debugger.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_scoped_resource_reservation.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/kernel.h"
#include "tests/core/system_test_context.h"

using boost::asio::ip::tcp;

TEST_CASE("An emulated stop reaches the connected GDB client as a stop reply",
          "[.][core][debugger_stop_reply]") {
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

    auto* process = Kernel::KProcess::Create(kernel);
    REQUIRE(process
                ->Initialize(kernel, Kernel::Svc::CreateProcessParameter{},
                             kernel.GetSystemResourceLimit(), false)
                .IsSuccess());
    Kernel::KProcess::Register(kernel, process);
    kernel.AppendNewProcess(process);
    SCOPE_EXIT {
        kernel.RemoveProcess(process);
        process->Close(kernel);
    };

    Kernel::KScopedResourceReservation reservation(kernel, process,
                                                   Kernel::LimitableResource::ThreadCountMax);
    REQUIRE(reservation.Succeeded());
    auto* thread = Kernel::KThread::Create(kernel);
    REQUIRE(Kernel::KThread::InitializeDummyThread(system, thread, process).IsSuccess());
    reservation.Commit();
    Kernel::KThread::Register(kernel, thread);

    Core::Debugger debugger{system, 0, true};
    const u16 port = debugger.Port();
    REQUIRE(port != 0);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
    boost::asio::io_context client_io;
    tcp::socket client{client_io};
    boost::system::error_code connect_error;
    do {
        client.close();
        client.connect({boost::asio::ip::address_v4::loopback(), port}, connect_error);
    } while (connect_error && std::chrono::steady_clock::now() < deadline);
    REQUIRE_FALSE(connect_error);

    bool notified = false;
    while (!notified && std::chrono::steady_clock::now() < deadline) {
        notified = debugger.NotifyThreadStopped(thread);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    REQUIRE(notified);

    std::string received;
    while (received.find('#') == std::string::npos &&
           std::chrono::steady_clock::now() < deadline) {
        if (client.available() > 0) {
            std::array<char, 512> buffer;
            received.append(buffer.data(), client.read_some(boost::asio::buffer(buffer)));
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    CHECK(received.starts_with("$T05"));
    CHECK(received.find(fmt::format("thread:{:x};", thread->GetThreadId())) != std::string::npos);

    tcp::acceptor occupant{client_io};
    occupant.open(tcp::v4());
#ifdef _WIN32
    occupant.set_option(
        boost::asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>{true});
#endif
    occupant.bind({boost::asio::ip::address_v4::loopback(), 0});
    occupant.listen();
    Core::Debugger refused{system, occupant.local_endpoint().port(), true};
    CHECK(refused.Port() == 0);
}

#ifdef __linux__
TEST_CASE("The debugger listens on loopback and releases its port when its server thread ends",
          "[.][core][debugger_stop_reply]") {
    ScopedSystemTestContext environment;
    Core::System system;
    Core::Debugger debugger{system, 0, true};
    const u16 port = debugger.Port();
    REQUIRE(port != 0);

    boost::asio::io_context client_io;
    {
        tcp::acceptor other_loopback_address{client_io};
        other_loopback_address.open(tcp::v4());
        boost::system::error_code bind_error;
        other_loopback_address.bind({boost::asio::ip::make_address_v4("127.0.0.2"), port},
                                    bind_error);
        CHECK_FALSE(bind_error);
    }

    tcp::socket client{client_io};
    client.open(tcp::v4());
    rlimit open_files{};
    REQUIRE(getrlimit(RLIMIT_NOFILE, &open_files) == 0);
    rlimit exhausted = open_files;
    exhausted.rlim_cur = 0;
    REQUIRE(setrlimit(RLIMIT_NOFILE, &exhausted) == 0);
    {
        SCOPE_EXIT {
            setrlimit(RLIMIT_NOFILE, &open_files);
        };
        boost::system::error_code reset_by_the_closing_listener;
        client.connect({boost::asio::ip::address_v4::loopback(), port},
                       reset_by_the_closing_listener);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (debugger.Port() != 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    }
    CHECK(debugger.Port() == 0);

    tcp::acceptor rebound{client_io};
    rebound.open(tcp::v4());
    rebound.set_option(tcp::acceptor::reuse_address(true));
    boost::system::error_code bind_error;
    rebound.bind({boost::asio::ip::address_v4::loopback(), port}, bind_error);
    CHECK_FALSE(bind_error);
}
#endif
