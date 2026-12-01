// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <clocale>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QEventLoop>
#include <QObject>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

#include "common/session_counter.h"
#include "core/core.h"
#include "core/hle/service/am/window_system.h"
#include "qt_common/session_delivery.h"

namespace {

using Log = std::vector<std::string>;

struct App {
    int argc = 1;
    char name[6] = "tests";
    char* argv[2] = {name, nullptr};
    QCoreApplication app{argc, argv};

    App() {
        std::setlocale(LC_ALL, "C");
    }
};

void Post(QObject* receiver, std::function<void()> action) {
    QMetaObject::invokeMethod(receiver, std::move(action), Qt::QueuedConnection);
}

struct Prompt {
    QEventLoop loop;
    bool accepted = false;
    bool closed = false;

    void Close(bool accept) {
        if (std::exchange(closed, true)) {
            return;
        }
        accepted = accept;
        loop.exit();
    }
};

void Answer(const std::weak_ptr<Prompt>& open, bool accept) {
    if (const auto prompt = open.lock()) {
        prompt->Close(accept);
    }
}

struct Frontend {
    Core::System& system;
    QObject receiver;
    Common::SessionCounter sessions;
    Core::System::FrontendSessionCallbacks published;
    Log log;
    std::string game;
    bool running = false;
    QTimer scan;
    bool scans_game_dirs = false;
    bool boot_fails = false;
    std::weak_ptr<Prompt> prompt;
    std::function<void()> while_loading;
    std::function<void()> while_stopping;
    std::function<void(std::weak_ptr<Prompt>)> answer_prompt = [](std::weak_ptr<Prompt> open) {
        Answer(open, false);
    };
    std::function<void(QEventLoop&)> answer_confirmation = [](QEventLoop& loop) { loop.quit(); };

    explicit Frontend(Core::System& system_) : system{system_} {
        scan.setSingleShot(true);
    }

    ~Frontend() {
        system.EndFrontendSession();
    }

    template <typename Action>
    auto Deliver(Action action) {
        return QtCommon::QueueForSession(&receiver, sessions, std::move(action));
    }

    void Populate() {
        if (scans_game_dirs && !running) {
            scan.start(0);
        }
    }

    void FinishScan() {
        for (int pass = 0; pass < 100 && scan.isActive(); ++pass) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        }
        QCoreApplication::processEvents();
    }

    void Boot(const std::string& name) {
        scan.stop();
        sessions.Claim();
        if (std::exchange(boot_fails, false)) {
            log.push_back("boot-failed:" + name);
            Populate();
            return;
        }
        game = name;
        if (const auto loading = std::exchange(while_loading, {})) {
            loading();
        }
        published = {
            .execute_program = Deliver([this](std::size_t index, const auto&) {
                Switch(game + ".p" + std::to_string(index));
            }),
            .exit = Deliver([this] { Exit(); }),
            .home_menu_launch =
                Deliver([this](u64, const std::string& path) { HomeMenuLaunch(path); }),
            .home_menu_return = sessions.ReturnsToHomeMenu()
                                    ? Core::System::HomeMenuReturnCallback{Deliver(
                                          [this] { HomeMenuReturnRequested(); })}
                                    : nullptr,
            .application_changed =
                Deliver([this](u64) { log.push_back("changed:" + game); }),
        };
        auto callbacks = published;
        system.StartFrontendSession(std::move(callbacks), [this] {
            running = true;
            log.push_back("boot:" + game + (sessions.ReturnsToHomeMenu() ? "+home" : ""));
        });
    }

    void Shutdown() {
        if (!running) {
            return;
        }
        sessions.BeginShutdown();
        if (const auto stopping = std::exchange(while_stopping, {})) {
            stopping();
        }
        QCoreApplication::processEvents();
        system.EndFrontendSession();
        sessions.End();
        running = false;
        log.push_back("stop:" + game);
        if (const auto open = std::exchange(prompt, {}).lock()) {
            open->Close(false);
        }
        Populate();
    }

    void BootGame(const std::string& name) {
        Shutdown();
        Boot(name);
    }

    void LaunchHomeMenu() {
        if (scan.isActive()) {
            QtCommon::ConnectOnceForSession(&scan, &QTimer::timeout, &receiver, sessions,
                                            [this] { LaunchHomeMenu(); });
            return;
        }
        BootGame("qlaunch");
    }

    void FallBackToHomeMenu() {
        if (!running && sessions.ReturnsToHomeMenu()) {
            sessions.SetReturnsToHomeMenu(false);
            LaunchHomeMenu();
        }
    }

    void Exit() {
        sessions.Replace([this] { Shutdown(); }, [this] { FallBackToHomeMenu(); });
    }

    void Switch(const std::string& target) {
        sessions.Replace([this] { Shutdown(); },
                         [this, target] {
                             Boot(target);
                             FallBackToHomeMenu();
                         });
    }

    void HomeMenuLaunch(const std::string& path) {
        sessions.Replace([this] { Shutdown(); },
                         [this, path] {
                             sessions.SetReturnsToHomeMenu(true);
                             Boot(path);
                             FallBackToHomeMenu();
                         });
    }

    void HomeMenuReturnRequested() {
        if (!sessions.ReturnsToHomeMenu() || !prompt.expired()) {
            return;
        }
        sessions.RunIfConfirmed(
            [this] {
                const auto open = std::make_shared<Prompt>();
                const auto shown = game;
                prompt = open;
                log.push_back("prompt:" + shown);
                Post(&receiver, [this, answer = std::weak_ptr{open}] { answer_prompt(answer); });
                open->loop.exec();
                log.push_back("prompt-closed:" + shown);
                return open->accepted;
            },
            [this] { Exit(); });
    }

    bool Confirm() {
        QEventLoop loop;
        Post(&receiver, [this, &loop] { answer_confirmation(loop); });
        loop.exec();
        return true;
    }

    void Restart() {
        sessions.RunIfConfirmed([this] { return Confirm(); }, [this] { Switch(game); });
    }

    void Stop() {
        sessions.RunIfConfirmed([this] { return Confirm(); }, [this] { Shutdown(); });
    }

    void Drop(const std::string& file) {
        sessions.RunIfConfirmed([this] { return Confirm(); }, [this, file] { BootGame(file); });
    }

    void ConfirmSwitch1HomeMenu() {
        sessions.RunIfConfirmed([this] { return Confirm(); }, [this] { LaunchHomeMenu(); });
    }
};

enum class Producer {
    GuestExit,
    ExecuteProgram,
    HomeMenuLaunch,
    GuestHome,
    HostHome,
    PromptAccept,
    PromptCancel,
    Restart,
    Stop,
    Drop,
    ApplicationChanged,
};

enum class Phase { Starting, Running, Replacing, ShuttingDown };

constexpr Producer producers[] = {
    Producer::GuestExit,
    Producer::ExecuteProgram,
    Producer::HomeMenuLaunch,
    Producer::GuestHome,
    Producer::HostHome,
    Producer::PromptAccept,
    Producer::PromptCancel,
    Producer::Restart,
    Producer::Stop,
    Producer::Drop,
    Producer::ApplicationChanged,
};

constexpr Phase phases[] = {Phase::Starting, Phase::Running, Phase::Replacing,
                            Phase::ShuttingDown};

bool IsModal(Producer producer) {
    return producer == Producer::PromptAccept || producer == Producer::PromptCancel ||
           producer == Producer::Restart || producer == Producer::Stop ||
           producer == Producer::Drop;
}

void RunConfirmation(Frontend& frontend, Producer producer) {
    switch (producer) {
    case Producer::Restart:
        return frontend.Restart();
    case Producer::Stop:
        return frontend.Stop();
    case Producer::Drop:
        return frontend.Drop("D");
    default:
        return;
    }
}

bool IsPrompt(Producer producer) {
    return producer == Producer::PromptAccept || producer == Producer::PromptCancel;
}

bool IsConfirmation(Producer producer) {
    return IsModal(producer) && !IsPrompt(producer);
}

Log PhaseLog(Phase phase) {
    switch (phase) {
    case Phase::Starting:
    case Phase::Running:
        return {"stop:A", "boot:B+home"};
    case Phase::Replacing:
        return {"stop:A", "boot:B+home", "stop:B", "boot:B.next+home"};
    case Phase::ShuttingDown:
        return {"stop:A", "boot:B+home", "stop:B"};
    }
    return {};
}

Log RunningEffect(Producer producer) {
    switch (producer) {
    case Producer::GuestExit:
        return {"stop:B", "boot:qlaunch"};
    case Producer::ExecuteProgram:
        return {"stop:B", "boot:B.p1+home"};
    case Producer::HomeMenuLaunch:
        return {"stop:B", "boot:C+home"};
    case Producer::GuestHome:
    case Producer::HostHome:
    case Producer::PromptCancel:
        return {"prompt:B", "prompt-closed:B"};
    case Producer::PromptAccept:
        return {"prompt:B", "prompt-closed:B", "stop:B", "boot:qlaunch"};
    case Producer::Restart:
        return {"stop:B", "boot:B+home"};
    case Producer::Stop:
        return {"stop:B"};
    case Producer::Drop:
        return {"stop:B", "boot:D"};
    case Producer::ApplicationChanged:
        return {"changed:B"};
    }
    return {};
}

Log Expected(Producer producer, Phase phase, bool stale) {
    Log expected{"boot:A+home"};
    if (stale && IsPrompt(producer)) {
        expected.push_back("prompt:A");
    }
    const auto transition = PhaseLog(phase);
    expected.insert(expected.end(), transition.begin(), transition.end());
    if (stale && IsPrompt(producer)) {
        expected.push_back("prompt-closed:A");
    }
    if (!stale && phase == Phase::Running) {
        const auto effect = RunningEffect(producer);
        expected.insert(expected.end(), effect.begin(), effect.end());
    }
    return expected;
}

void ToPhase(Frontend& frontend, Phase phase, std::function<void()> act) {
    switch (phase) {
    case Phase::Starting:
        frontend.while_loading = std::move(act);
        frontend.Switch("B");
        return;
    case Phase::Running:
        frontend.Switch("B");
        act();
        return;
    case Phase::Replacing:
        frontend.Switch("B");
        frontend.while_stopping = std::move(act);
        frontend.Switch("B.next");
        return;
    case Phase::ShuttingDown:
        frontend.Switch("B");
        frontend.while_stopping = std::move(act);
        frontend.Shutdown();
        return;
    }
}

}

TEST_CASE("Every session producer acts only for its own running session",
          "[home-menu][session_counter]") {
    App app;
    Core::System system;
    Service::AM::WindowSystem window{system};

    for (const auto producer : producers) {
        for (const auto phase : phases) {
            for (const bool stale : {true, false}) {
                if (!stale && phase == Phase::Starting && IsConfirmation(producer)) {
                    continue;
                }
                CAPTURE(static_cast<int>(producer), static_cast<int>(phase), stale);
                Frontend frontend{system};
                frontend.sessions.SetReturnsToHomeMenu(true);
                frontend.Boot("A");

                std::optional<bool> home_consumed;
                std::optional<bool> home_published;
                const auto press_home = [&] {
                    if (producer == Producer::HostHome) {
                        std::thread input{[&] { home_consumed = system.RequestHomeMenuReturn(); }};
                        input.join();
                    } else {
                        window.OnSystemButtonPress(
                            Service::AM::SystemButtonType::HomeButtonShortPressing);
                        home_published = system.ReturnsToHomeMenu();
                    }
                };
                const auto guest = [&](const Core::System::FrontendSessionCallbacks& source) {
                    switch (producer) {
                    case Producer::GuestExit:
                        return source.exit();
                    case Producer::ExecuteProgram:
                        return source.execute_program(1, nullptr);
                    case Producer::HomeMenuLaunch:
                        return source.home_menu_launch(0x0400000000001000, "C");
                    case Producer::GuestHome:
                    case Producer::HostHome:
                        return source.home_menu_return();
                    case Producer::ApplicationChanged:
                        return source.application_changed(1);
                    default:
                        return;
                    }
                };
                const auto fire_current = [&] {
                    switch (producer) {
                    case Producer::GuestExit:
                        system.Exit();
                        break;
                    case Producer::ExecuteProgram:
                        system.ExecuteProgram(1);
                        break;
                    case Producer::HomeMenuLaunch:
                        system.LaunchFromHomeMenuInNewSession(0x0400000000001000, "C");
                        break;
                    case Producer::GuestHome:
                    case Producer::HostHome:
                    case Producer::PromptAccept:
                    case Producer::PromptCancel:
                        frontend.answer_prompt = [&](std::weak_ptr<Prompt> open) {
                            Answer(open, producer == Producer::PromptAccept);
                        };
                        press_home();
                        break;
                    case Producer::Restart:
                    case Producer::Stop:
                    case Producer::Drop:
                        RunConfirmation(frontend, producer);
                        break;
                    case Producer::ApplicationChanged:
                        system.NotifyApplicationChanged(1);
                        break;
                    }
                    QCoreApplication::processEvents();
                };

                if (!stale) {
                    ToPhase(frontend, phase, fire_current);
                } else if (IsPrompt(producer)) {
                    frontend.answer_prompt = [&](std::weak_ptr<Prompt> open) {
                        ToPhase(frontend, phase, [&, open] {
                            CHECK(open.lock()->closed);
                            Answer(open, producer == Producer::PromptAccept);
                        });
                    };
                    frontend.published.home_menu_return();
                    QCoreApplication::processEvents();
                } else if (IsModal(producer)) {
                    frontend.answer_confirmation = [&](QEventLoop& loop) {
                        ToPhase(frontend, phase, [&] { loop.quit(); });
                    };
                    RunConfirmation(frontend, producer);
                } else {
                    const auto source = frontend.published;
                    ToPhase(frontend, phase, [&] {
                        guest(source);
                        QCoreApplication::processEvents();
                    });
                }
                QCoreApplication::processEvents();

                CHECK(frontend.log == Expected(producer, phase, stale));
                const bool published = phase != Phase::Starting;
                if (home_consumed) {
                    CHECK(*home_consumed == published);
                }
                if (home_published) {
                    CHECK(*home_published == published);
                }
            }
        }
    }
}

TEST_CASE("A Home prompt left open across a program switch cannot close the new program",
          "[home-menu][session_counter]") {
    App app;
    Core::System system;
    Service::AM::WindowSystem window{system};
    Frontend frontend{system};
    frontend.sessions.SetReturnsToHomeMenu(true);
    frontend.Boot("A");

    frontend.answer_prompt = [&](std::weak_ptr<Prompt> open) {
        system.ExecuteProgram(1);
        QCoreApplication::processEvents();
        CHECK(open.lock()->closed);
        Answer(open, true);
    };
    window.OnSystemButtonPress(Service::AM::SystemButtonType::HomeButtonShortPressing);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    CHECK(frontend.log ==
          Log{"boot:A+home", "prompt:A", "stop:A", "boot:A.p1+home", "prompt-closed:A"});
    CHECK(frontend.running);
    CHECK(frontend.sessions.ReturnsToHomeMenu());

    frontend.answer_prompt = [](std::weak_ptr<Prompt> open) { Answer(open, true); };
    window.OnSystemButtonPress(Service::AM::SystemButtonType::HomeButtonShortPressing);
    window.OnSystemButtonPress(Service::AM::SystemButtonType::HomeButtonShortPressing);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();

    CHECK(frontend.log == Log{"boot:A+home", "prompt:A", "stop:A", "boot:A.p1+home",
                              "prompt-closed:A", "prompt:A.p1", "prompt-closed:A.p1",
                              "stop:A.p1", "boot:qlaunch"});
    CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());
    CHECK_FALSE(system.ReturnsToHomeMenu());
}

TEST_CASE("A host input thread keeps the session callback it read while the next one is published",
          "[home-menu][session_counter]") {
    static std::atomic<bool> entered;
    static std::atomic<bool> released;
    static std::atomic<bool> callback_destroyed;
    entered = false;
    released = false;
    callback_destroyed = false;
    struct Lifetime {
        ~Lifetime() {
            callback_destroyed = true;
        }
    };

    Core::System system;
    system.StartFrontendSession(
        {.home_menu_return =
             [lifetime = std::make_shared<Lifetime>()] {
                 entered = true;
                 const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
                 while (!released && std::chrono::steady_clock::now() < deadline) {
                     std::this_thread::yield();
                 }
             }},
        [] {});

    std::thread input{[&system] { system.RequestHomeMenuReturn(); }};
    const auto entry_deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!entered && std::chrono::steady_clock::now() < entry_deadline) {
        std::this_thread::yield();
    }
    if (!entered) {
        input.join();
    }
    REQUIRE(entered);
    auto next_session = std::async(std::launch::async, [&system] {
        system.EndFrontendSession();
        system.StartFrontendSession({.home_menu_return = [] {}}, [] {});
    });
    CHECK(next_session.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
    CHECK_FALSE(callback_destroyed);
    released = true;
    input.join();
    next_session.wait();
    CHECK(callback_destroyed);
    CHECK(system.ReturnsToHomeMenu());
    system.EndFrontendSession();
    CHECK_FALSE(system.ReturnsToHomeMenu());
}

TEST_CASE("A frontend transition owns the outgoing game's exit in both queue orders",
          "[home-menu][session_counter]") {
    App app;
    Core::System system;

    for (const bool during_shutdown : {true, false}) {
        for (const std::string target : {"A", "A.p1"}) {
            CAPTURE(during_shutdown, target);
            Frontend frontend{system};
            frontend.sessions.SetReturnsToHomeMenu(true);
            frontend.Boot("A");
            const auto outgoing = frontend.published;
            if (during_shutdown) {
                frontend.while_stopping = [&outgoing] { outgoing.exit(); };
            }

            frontend.Switch(target);
            if (!during_shutdown) {
                outgoing.exit();
            }
            QCoreApplication::processEvents();

            CHECK(frontend.log == Log{"boot:A+home", "stop:A", "boot:" + target + "+home"});
            CHECK(frontend.running);
            CHECK(frontend.sessions.ReturnsToHomeMenu());

            system.Exit();
            system.Exit();
            QCoreApplication::processEvents();
            CHECK(frontend.log == Log{"boot:A+home", "stop:A", "boot:" + target + "+home",
                                      "stop:" + target, "boot:qlaunch"});
            CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());

            frontend.sessions.SetReturnsToHomeMenu(true);
            frontend.while_stopping = [&system] { system.Exit(); };
            frontend.Shutdown();
            QCoreApplication::processEvents();
            CHECK_FALSE(frontend.running);
            CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());
            CHECK(frontend.log.back() == "stop:qlaunch");
        }
    }
}

TEST_CASE("A deferred Home Menu return runs only in the idle period that scheduled it",
          "[home-menu][session_counter]") {
    App app;
    Core::System system;

    enum class Meanwhile {
        Nothing,
        DirectBootEnds,
        DirectBootFails,
        DirectBootAtScanEnd,
        Switch1Confirmation,
    };
    for (const auto meanwhile :
         {Meanwhile::Nothing, Meanwhile::DirectBootEnds, Meanwhile::DirectBootFails,
          Meanwhile::DirectBootAtScanEnd, Meanwhile::Switch1Confirmation}) {
        CAPTURE(static_cast<int>(meanwhile));
        Frontend frontend{system};
        frontend.scans_game_dirs = true;
        frontend.sessions.SetReturnsToHomeMenu(true);
        frontend.Boot("A");
        if (meanwhile == Meanwhile::DirectBootAtScanEnd) {
            QObject::connect(
                &frontend.scan, &QTimer::timeout, &frontend.receiver,
                [&frontend] { frontend.BootGame("D"); }, Qt::SingleShotConnection);
        }

        frontend.Exit();
        REQUIRE(frontend.log == Log{"boot:A+home", "stop:A"});
        REQUIRE(frontend.scan.isActive());

        Log expected{"boot:A+home", "stop:A"};
        switch (meanwhile) {
        case Meanwhile::Nothing:
            frontend.FinishScan();
            expected.insert(expected.end(), {"boot:qlaunch", "stop:qlaunch"});
            break;
        case Meanwhile::DirectBootEnds:
            frontend.BootGame("D");
            frontend.Shutdown();
            frontend.FinishScan();
            expected.insert(expected.end(), {"boot:D", "stop:D"});
            break;
        case Meanwhile::DirectBootFails:
            frontend.boot_fails = true;
            frontend.BootGame("D");
            frontend.FinishScan();
            expected.push_back("boot-failed:D");
            break;
        case Meanwhile::DirectBootAtScanEnd:
            frontend.FinishScan();
            expected.insert(expected.end(), {"boot:D", "stop:D"});
            break;
        case Meanwhile::Switch1Confirmation:
            frontend.answer_confirmation = [&frontend](QEventLoop& loop) {
                frontend.FinishScan();
                loop.quit();
            };
            frontend.ConfirmSwitch1HomeMenu();
            expected.insert(expected.end(), {"boot:qlaunch", "stop:qlaunch"});
            break;
        }
        frontend.Shutdown();
        frontend.Populate();
        frontend.FinishScan();

        CHECK(frontend.log == expected);
        CHECK_FALSE(frontend.running);
        CHECK_FALSE(frontend.sessions.ReturnsToHomeMenu());
    }
}
