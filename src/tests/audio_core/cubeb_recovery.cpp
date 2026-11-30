// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <cubeb/cubeb.h>

#include "audio_core/sink/cubeb_sink.h"
#include "audio_core/sink/sink_stream.h"
#include "core/core.h"

namespace {
using namespace std::chrono_literals;

struct Device {
    std::atomic<unsigned> opens{};
    std::atomic<unsigned> starts{};
    std::atomic<unsigned> destroys{};
    std::atomic<bool> available{true};
    std::mutex open_mutex;
    std::vector<std::chrono::steady_clock::time_point> open_times;
    cubeb_state_callback callback{};
    void* user{};

    void RecordOpen() {
        std::scoped_lock lock{open_mutex};
        ++opens;
        open_times.push_back(std::chrono::steady_clock::now());
    }

    bool OpenSpacing(std::chrono::steady_clock::duration* spacing) {
        std::scoped_lock lock{open_mutex};
        if (open_times.size() < 2) {
            return false;
        }
        *spacing = open_times.back() - open_times[open_times.size() - 2];
        return true;
    }
};

struct TestClock {
    std::atomic<std::int64_t> nanos{};

    std::chrono::steady_clock::time_point Now() const {
        return std::chrono::steady_clock::time_point{std::chrono::nanoseconds{nanos.load()}};
    }

    void Advance(std::chrono::seconds by) {
        nanos += std::chrono::duration_cast<std::chrono::nanoseconds>(by).count();
    }
};

Device* device{};
cubeb* const fake_context = reinterpret_cast<cubeb*>(1);
cubeb_stream* const fake_stream = reinterpret_cast<cubeb_stream*>(1);

struct Fixture {
    Fixture() {
        device = &mock;
    }
    ~Fixture() {
        device = nullptr;
    }

    AudioCore::Sink::CubebRecoveryClock MakeRecoveryClock() {
        return AudioCore::Sink::CubebRecoveryClock{
            [this] { return clock.Now(); },
            {},
            [this](std::unique_lock<std::mutex>& lock, std::stop_token stop) {
                Wait(lock, stop);
            }};
    }

    void Wait(std::unique_lock<std::mutex>& lock, std::stop_token stop) {
        lock.unlock();
        std::unique_lock gate{gate_mutex};
        ++entered;
        entered_cv.notify_all();
        ticks_cv.wait(gate, stop, [this] { return ticks > 0; });
        if (ticks > 0) {
            --ticks;
        }
        gate.unlock();
        lock.lock();
    }

    void WaitParked() {
        std::unique_lock gate{gate_mutex};
        REQUIRE(entered_cv.wait_for(gate, 2s, [this] { return entered >= 1; }));
    }

    void NoteWait() {
        std::scoped_lock gate{wait_mutex};
        ++waits;
        wait_cv.notify_all();
    }

    bool WaitEntered(int target = 1) {
        std::unique_lock gate{wait_mutex};
        return wait_cv.wait_for(gate, 2s, [this, target] { return waits >= target; });
    }

    void ReleaseTick(std::chrono::seconds advance = 0s) {
        std::unique_lock gate{gate_mutex};
        clock.Advance(advance);
        const int target = entered + 1;
        ++ticks;
        ticks_cv.notify_all();
        REQUIRE(entered_cv.wait_for(gate, 2s, [this, target] { return entered >= target; }));
    }

    std::mutex gate_mutex;
    std::condition_variable_any ticks_cv;
    std::condition_variable_any entered_cv;
    std::mutex wait_mutex;
    std::condition_variable_any wait_cv;
    int ticks{};
    int entered{};
    int waits{};
    TestClock clock;
    Device mock;
};
}

extern "C" {
int __real_cubeb_init(cubeb**, const char*, const char*);
void __real_cubeb_destroy(cubeb*);
int __real_cubeb_get_max_channel_count(cubeb*, uint32_t*);
int __real_cubeb_get_min_latency(cubeb*, cubeb_stream_params*, uint32_t*);
int __real_cubeb_stream_init(cubeb*, cubeb_stream**, const char*, cubeb_devid,
                            cubeb_stream_params*, cubeb_devid, cubeb_stream_params*, uint32_t,
                            cubeb_data_callback, cubeb_state_callback, void*);
void __real_cubeb_stream_destroy(cubeb_stream*);
int __real_cubeb_stream_start(cubeb_stream*);
int __real_cubeb_stream_stop(cubeb_stream*);

int __wrap_cubeb_init(cubeb** context, const char* name, const char* backend) {
    if (!device) {
        return __real_cubeb_init(context, name, backend);
    }
    *context = fake_context;
    return CUBEB_OK;
}

void __wrap_cubeb_destroy(cubeb* context) {
    if (context != fake_context) {
        __real_cubeb_destroy(context);
    }
}

int __wrap_cubeb_get_max_channel_count(cubeb* context, uint32_t* channels) {
    if (context != fake_context) {
        return __real_cubeb_get_max_channel_count(context, channels);
    }
    *channels = 2;
    return CUBEB_OK;
}

int __wrap_cubeb_get_min_latency(cubeb* context, cubeb_stream_params* params, uint32_t* latency) {
    if (context != fake_context) {
        return __real_cubeb_get_min_latency(context, params, latency);
    }
    *latency = 960;
    return CUBEB_OK;
}

int __wrap_cubeb_stream_init(cubeb* context, cubeb_stream** stream, const char* name,
                            cubeb_devid input, cubeb_stream_params* in_params, cubeb_devid output,
                            cubeb_stream_params* out_params, uint32_t latency,
                            cubeb_data_callback data, cubeb_state_callback state, void* user) {
    if (context != fake_context) {
        return __real_cubeb_stream_init(context, stream, name, input, in_params, output, out_params,
                                        latency, data, state, user);
    }
    const bool available = device->available;
    device->RecordOpen();
    if (!available) {
        return CUBEB_ERROR_DEVICE_UNAVAILABLE;
    }
    device->callback = state;
    device->user = user;
    *stream = fake_stream;
    return CUBEB_OK;
}

void __wrap_cubeb_stream_destroy(cubeb_stream* stream) {
    if (stream == fake_stream) {
        ++device->destroys;
    } else {
        __real_cubeb_stream_destroy(stream);
    }
}

int __wrap_cubeb_stream_start(cubeb_stream* stream) {
    if (stream != fake_stream) {
        return __real_cubeb_stream_start(stream);
    }
    ++device->starts;
    return CUBEB_OK;
}

int __wrap_cubeb_stream_stop(cubeb_stream* stream) {
    return stream == fake_stream ? CUBEB_OK : __real_cubeb_stream_stop(stream);
}
}

TEST_CASE("Cubeb retries a lost sink and honors pause and resume during reopen",
          "[audio_core][cubeb_recovery]") {
    Fixture fixture;
    Core::System system;
    AudioCore::Sink::CubebSink sink("auto", fixture.MakeRecoveryClock());
    auto* stream = sink.AcquireSinkStream(system, 2, "recovery-fixture",
                                          AudioCore::Sink::StreamType::Out);
    REQUIRE(stream);
    fixture.WaitParked();
    REQUIRE(fixture.mock.opens == 1);
    stream->Start();
    REQUIRE(fixture.mock.starts == 1);
    fixture.mock.available = false;
    fixture.mock.callback(fake_stream, fixture.mock.user, CUBEB_STATE_ERROR);
    fixture.ReleaseTick();
    CHECK(fixture.mock.opens == 2);
    CHECK(fixture.mock.destroys == 1);
    stream->Stop();
    CHECK(stream->IsPaused());
    unsigned expected_starts = 1;
    SECTION("a paused stream stays paused") {}
    SECTION("a resume is retained even when the backend is absent") {
        stream->Start();
        CHECK_FALSE(stream->IsPaused());
        expected_starts = 2;
    }
    fixture.mock.available = true;
    fixture.ReleaseTick();
    CHECK(fixture.mock.opens == 3);
    CHECK(fixture.mock.starts == expected_starts);
    stream->Finalize();
    stream->Finalize();
    CHECK(fixture.mock.starts == expected_starts);
    CHECK(fixture.mock.destroys == 2);
    sink.CloseStream(stream);
    CHECK(fixture.mock.destroys == 2);
}

TEST_CASE("Cubeb reopens a started stream whose callbacks stop for more than five seconds",
          "[audio_core][cubeb_recovery]") {
    Fixture fixture;
    Core::System system;
    AudioCore::Sink::CubebSink sink("auto", fixture.MakeRecoveryClock());
    auto* stream = sink.AcquireSinkStream(system, 2, "stall-fixture",
                                          AudioCore::Sink::StreamType::Out);
    REQUIRE(stream);
    fixture.WaitParked();
    stream->Start();
    REQUIRE(fixture.mock.starts == 1);
    SECTION("exactly five seconds of silence do not reopen") {
        fixture.ReleaseTick(5s);
        CHECK(fixture.mock.opens == 1);
        fixture.ReleaseTick(1s);
        CHECK(fixture.mock.opens == 1);
        fixture.ReleaseTick();
        CHECK(fixture.mock.opens == 2);
        CHECK(fixture.mock.destroys == 1);
    }
    SECTION("a first check later than five seconds still needs a second one") {
        fixture.ReleaseTick(6s);
        CHECK(fixture.mock.opens == 1);
        fixture.ReleaseTick();
        CHECK(fixture.mock.opens == 2);
        CHECK(fixture.mock.destroys == 1);
    }
    stream->Finalize();
}

template <typename Sink>
bool DestroyWithin(std::unique_ptr<Sink>& sink, std::chrono::steady_clock::duration limit) {
    auto* raw = sink.release();
    std::mutex done_mutex;
    std::condition_variable_any done_cv;
    bool done = false;
    std::thread([raw, &done_mutex, &done_cv, &done] {
        delete raw;
        std::scoped_lock lock{done_mutex};
        done = true;
        done_cv.notify_all();
    }).detach();
    std::unique_lock lock{done_mutex};
    return done_cv.wait_for(lock, limit, [&done] { return done; });
}

TEST_CASE("Cubeb watchdog polls, sweeps and stops through the default wait",
          "[audio_core][cubeb_recovery]") {
    CHECK(AudioCore::Sink::CubebRecoveryClock{}.poll_interval == std::chrono::seconds{1});
    Fixture fixture;
    Core::System system;

    SECTION("a regular poll reaches the stream and reopens a lost device") {
        AudioCore::Sink::CubebRecoveryClock clock;
        clock.now = [&fixture] { return fixture.clock.Now(); };
        clock.poll_interval = std::chrono::milliseconds{20};
        auto sink = std::make_unique<AudioCore::Sink::CubebSink>("auto", clock);
        auto* stream = sink->AcquireSinkStream(system, 2, "poll-fixture",
                                               AudioCore::Sink::StreamType::Out);
        REQUIRE(stream);
        stream->Start();
        REQUIRE(fixture.mock.starts == 1);
        fixture.mock.available = false;
        fixture.mock.callback(fake_stream, fixture.mock.user, CUBEB_STATE_ERROR);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (fixture.mock.opens < 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
        CHECK(fixture.mock.opens >= 2);
        CHECK(fixture.mock.destroys == 1);
        REQUIRE(DestroyWithin(sink, 2s));
    }

    SECTION("the poll interval spaces the reopen attempts apart") {
        AudioCore::Sink::CubebRecoveryClock clock;
        clock.now = [&fixture] { return fixture.clock.Now(); };
        clock.poll_interval = std::chrono::milliseconds{20};
        auto sink = std::make_unique<AudioCore::Sink::CubebSink>("auto", clock);
        auto* stream = sink->AcquireSinkStream(system, 2, "throttle-fixture",
                                               AudioCore::Sink::StreamType::Out);
        REQUIRE(stream);
        stream->Start();
        fixture.mock.available = false;
        fixture.mock.callback(fake_stream, fixture.mock.user, CUBEB_STATE_ERROR);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        std::chrono::steady_clock::duration spacing{};
        while (!fixture.mock.OpenSpacing(&spacing) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(5ms);
        }
        REQUIRE(fixture.mock.OpenSpacing(&spacing));
        CHECK(spacing >= std::chrono::milliseconds{15});
        REQUIRE(DestroyWithin(sink, 2s));
    }

    SECTION("a stop during the wait ends the thread well before the interval") {
        AudioCore::Sink::CubebRecoveryClock clock;
        clock.now = [&fixture] { return fixture.clock.Now(); };
        clock.poll_interval = std::chrono::seconds{10};
        clock.on_wait = [&fixture] { fixture.NoteWait(); };
        auto sink = std::make_unique<AudioCore::Sink::CubebSink>("auto", clock);
        auto* stream = sink->AcquireSinkStream(system, 2, "waitstop-fixture",
                                               AudioCore::Sink::StreamType::Out);
        REQUIRE(stream);
        stream->Start();
        REQUIRE(fixture.WaitEntered());
        const auto requested = std::chrono::steady_clock::now();
        REQUIRE(DestroyWithin(sink, 1s));
        CHECK(std::chrono::steady_clock::now() - requested < 1s);
    }

    SECTION("an immediate stop ends the thread") {
        AudioCore::Sink::CubebRecoveryClock clock;
        clock.now = [&fixture] { return fixture.clock.Now(); };
        clock.poll_interval = std::chrono::seconds{10};
        auto sink = std::make_unique<AudioCore::Sink::CubebSink>("auto", clock);
        auto* stream = sink->AcquireSinkStream(system, 2, "immstop-fixture",
                                               AudioCore::Sink::StreamType::Out);
        REQUIRE(stream);
        stream->Start();
        REQUIRE(DestroyWithin(sink, 2s));
    }
}
