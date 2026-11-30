// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QObject>

#include <catch2/catch_test_macros.hpp>

#include "common/session_counter.h"

namespace {

enum class ExitDelivery { DuringShutdown, AfterReplacement };

struct Frontend {
    QObject context;
    Common::SessionCounter sessions;
    std::vector<std::string> boots;
    ExitDelivery delivery = ExitDelivery::DuringShutdown;
    bool running = false;
    bool guest_acknowledged_exit = false;

    void Boot(const std::string& name) {
        boots.push_back(name + (sessions.ReturnsToHomeMenu() ? "+home" : ""));
        running = true;
        guest_acknowledged_exit = false;
    }

    void QueueGuestExit() {
        QMetaObject::invokeMethod(
            &context,
            [this, session = sessions.Current()] {
                if (sessions.Accepts(session)) {
                    Exit();
                }
            },
            Qt::QueuedConnection);
    }

    void Shutdown() {
        if (!running) {
            return;
        }
        sessions.BeginShutdown();
        if (!std::exchange(guest_acknowledged_exit, true)) {
            QueueGuestExit();
        }
        if (delivery == ExitDelivery::DuringShutdown) {
            QCoreApplication::processEvents();
        }
        running = false;
        sessions.End();
    }

    void FallBackToHomeMenu() {
        if (!running && sessions.ReturnsToHomeMenu()) {
            sessions.SetReturnsToHomeMenu(false);
            Boot("qlaunch");
        }
    }

    void Exit() {
        sessions.Replace([this] { Shutdown(); }, [this] { FallBackToHomeMenu(); });
    }

    void Switch(const std::string& target) {
        sessions.Replace([this] { Shutdown(); },
                         [this, &target] {
                             Boot(target);
                             FallBackToHomeMenu();
                         });
    }
};

}

TEST_CASE("A frontend transition owns the outgoing game's exit in both queue orders",
          "[home-menu][session_counter]") {
    int argc = 1;
    char name[] = "tests";
    char* argv[] = {name, nullptr};
    QCoreApplication app(argc, argv);

    for (const auto delivery : {ExitDelivery::DuringShutdown, ExitDelivery::AfterReplacement}) {
        for (const std::string target : {"game", "game.program1"}) {
            CAPTURE(delivery == ExitDelivery::DuringShutdown, target);
            Frontend frontend;
            frontend.delivery = delivery;
            frontend.sessions.SetReturnsToHomeMenu(true);
            frontend.Boot("game");

            frontend.Switch(target);
            QCoreApplication::processEvents();

            CHECK(frontend.boots == std::vector<std::string>{"game+home", target + "+home"});
            CHECK(frontend.running);
            CHECK(frontend.sessions.ReturnsToHomeMenu());

            frontend.QueueGuestExit();
            frontend.QueueGuestExit();
            QCoreApplication::processEvents();
            CHECK(frontend.boots ==
                  std::vector<std::string>{"game+home", target + "+home", "qlaunch"});
            CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());

            frontend.sessions.SetReturnsToHomeMenu(true);
            frontend.Shutdown();
            QCoreApplication::processEvents();
            CHECK_FALSE(frontend.running);
            CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());
            CHECK(frontend.boots.size() == 3);
        }
    }
}
