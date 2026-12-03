// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/nx2_present.h"
#include "video_core/engines/native_upscale.h"

TEST_CASE("Nx2 presentation crops preserve the native allocation extent", "[nx2_video]") {
    const auto crop = Service::Nx2PresentCrop(0, 1279 | (719 << 16), 2, 3840, 2160);
    CHECK(crop.left == 0);
    CHECK(crop.top == 0);
    CHECK(crop.right == 1280);
    CHECK(crop.bottom == 720);
    const auto disabled = Service::Nx2PresentCrop(0, 1279 | (719 << 16), 1, 3840, 2160);
    CHECK(disabled.right == 3840);
    CHECK(disabled.bottom == 2160);
}

TEST_CASE("Nx2 presentation crops decode inclusive coordinates and clip to the image", "[nx2_video]") {
    const auto crop = Service::Nx2PresentCrop(16 | (32 << 16), 4095 | (4095 << 16), 2, 3840, 2160);
    CHECK(crop.left == 16);
    CHECK(crop.top == 32);
    CHECK(crop.right == 3840);
    CHECK(crop.bottom == 2160);
    const auto pixel = Service::Nx2PresentCrop(16 | (32 << 16), 16 | (32 << 16), 2, 3840, 2160);
    CHECK(pixel.GetWidth() == 1);
    CHECK(pixel.GetHeight() == 1);
    const auto maximum = Service::Nx2PresentCrop(0, 0xffffffff, 2, 65536, 65536);
    CHECK(maximum.right == 65536);
    CHECK(maximum.bottom == 65536);
}

TEST_CASE("Nx2 presentation ignores empty or reversed crop metadata", "[nx2_video]") {
    for (const u32 origin : {3840U, 2160U << 16, 32U | (32U << 16)}) {
        const auto crop = Service::Nx2PresentCrop(origin, 15 | (15 << 16), 2, 3840, 2160);
        CHECK(crop.left == 0);
        CHECK(crop.top == 0);
        CHECK(crop.right == 3840);
        CHECK(crop.bottom == 2160);
    }
}

TEST_CASE("Nx2 presentation honors vertical inversion independently of crop flags", "[nx2_video]") {
    using Service::android::BufferTransformFlags;
    CHECK(Service::Nx2PresentTransform(0x00040003) == BufferTransformFlags::FlipV);
    CHECK(Service::Nx2PresentTransform(0x00040000) == BufferTransformFlags::FlipV);
    CHECK(Service::Nx2PresentTransform(0x00000003) == BufferTransformFlags::Unset);
    CHECK(Service::Nx2PresentTransform(0) == BufferTransformFlags::Unset);
}

TEST_CASE("Native upscale uses active regions inside larger texture allocations", "[nx2_video]") {
    const std::array<u32, 12> parameters{128, 40, 23, 1, 0, 0, 959, 539, 0, 0, 1919, 1079};
    const auto regions = Tegra::Engines::DecodeNativeUpscaleRegions(
        parameters, {128, 1, 1}, {40, 23, 1}, {960, 540}, {3840, 2160});
    REQUIRE(regions);
    CHECK(regions->source == std::array<u32, 4>{0, 0, 960, 540});
    CHECK(regions->destination == std::array<u32, 4>{0, 0, 1920, 1080});

    auto offset = parameters;
    offset[4] = 16;
    offset[5] = 8;
    offset[8] = 32;
    offset[9] = 16;
    const auto subregion = Tegra::Engines::DecodeNativeUpscaleRegions(
        offset, {128, 1, 1}, {40, 23, 1}, {960, 540}, {3840, 2160});
    REQUIRE(subregion);
    CHECK(subregion->source[0] == 16);
    CHECK(subregion->destination[1] == 16);

    const std::array<u32, 12> xenoblade{160, 40, 15, 1, 0, 0, 1279, 719, 0, 0, 1919, 1079};
    const auto handheld = Tegra::Engines::DecodeNativeUpscaleRegions(
        xenoblade, {128, 1, 1}, {40, 15, 1}, {1280, 720}, {3840, 2160});
    REQUIRE(handheld);
    CHECK(handheld->source == std::array<u32, 4>{0, 0, 1280, 720});
    CHECK(handheld->destination == std::array<u32, 4>{0, 0, 1920, 1080});
}

TEST_CASE("Native upscale rejects incompatible or invalid region parameters", "[nx2_video]") {
    const std::array<u32, 12> parameters{128, 40, 23, 1, 0, 0, 959, 539, 0, 0, 1919, 1079};
    CHECK_FALSE(Tegra::Engines::DecodeNativeUpscaleRegions(
        parameters, {128, 1, 1}, {41, 23, 1}, {960, 540}, {3840, 2160}));
    CHECK_FALSE(Tegra::Engines::DecodeNativeUpscaleRegions(
        parameters, {64, 2, 1}, {40, 23, 1}, {960, 540}, {3840, 2160}));
    CHECK_FALSE(Tegra::Engines::DecodeNativeUpscaleRegions(
        parameters, {64, 1, 2}, {40, 23, 1}, {960, 540}, {3840, 2160}));
    CHECK_FALSE(Tegra::Engines::DecodeNativeUpscaleRegions(
        std::span{parameters}.first(11), {128, 1, 1}, {40, 23, 1}, {960, 540}, {3840, 2160}));
    for (const std::pair<std::size_t, u32> invalid : {
             std::pair<std::size_t, u32>{6, 960}, {7, 540}, {10, 3840}, {11, 2160},
             {10, 0xffffffff}, {4, 960}, {8, 1920}, {10, 100}}) {
        auto malformed = parameters;
        malformed[invalid.first] = invalid.second;
        CHECK_FALSE(Tegra::Engines::DecodeNativeUpscaleRegions(
            malformed, {128, 1, 1}, {40, 23, 1}, {960, 540}, {3840, 2160}));
    }
}

TEST_CASE("Native upscale accepts only the formats it can copy", "[nx2_video]") {
    using Tegra::Engines::IsNativeUpscaleFormat;
    using Tegra::Texture::TextureFormat;
    CHECK(IsNativeUpscaleFormat(TextureFormat::A2B10G10R10));
    CHECK(IsNativeUpscaleFormat(TextureFormat::A8B8G8R8));
    CHECK(IsNativeUpscaleFormat(TextureFormat::B10G11R11));
    CHECK(IsNativeUpscaleFormat(TextureFormat::R16G16B16A16));
    CHECK_FALSE(IsNativeUpscaleFormat(TextureFormat::BC7U));
    CHECK_FALSE(IsNativeUpscaleFormat(TextureFormat::DXN1));
    CHECK_FALSE(IsNativeUpscaleFormat(TextureFormat::R16G16));
}

TEST_CASE("Native upscale finds the sRGB decode in half or single precision", "[nx2_video]") {
    using Tegra::Engines::FindNativeSrgbDecode;
    const auto decodes = [](std::initializer_list<u32> code) {
        bool threshold = false, exponent = false;
        FindNativeSrgbDecode(std::span{code.begin(), code.size()}, threshold, exponent);
        return threshold && exponent;
    };
    CHECK(decodes({0x7434, 0x292d292d, 0, 0, 0x7832, 0x40cc40cc, 0, 0}));
    CHECK(decodes({0x780b, 0x3d25aee6, 0, 0, 0x7820, 0x4019999a, 0, 0}));
    CHECK(decodes({0x7434, 0x292d292d, 0, 0, 0x7820, 0x4019999a, 0, 0}));
    CHECK_FALSE(decodes({0x780b, 0x3d25aee6, 0, 0, 0x7820, 0x40199999, 0, 0}));
    CHECK_FALSE(decodes({0x780b, 0x3d25aee6, 0, 0}));
    CHECK_FALSE(decodes({0x7820, 0x4019999a, 0, 0}));
    CHECK_FALSE(decodes({0x7821, 0x3d25aee6, 0, 0, 0x780b, 0x4019999a, 0, 0}));
    CHECK_FALSE(decodes({0, 0x780b, 0x3d25aee6, 0, 0, 0x7820, 0x4019999a, 0}));
}

namespace {

struct PresentWaitTrace {
    std::vector<std::string> calls;
    bool previous_ready = true;
    bool gpu_waits = false;
};

std::vector<std::string> RunPresentWait(Service::Nx2PresentWait policy, bool previous_ready,
                                        bool gpu_waits) {
    PresentWaitTrace trace{{}, previous_ready, gpu_waits};
    const auto name = [](Service::Nx2Fence fence) {
        return fence.id == 1 ? std::string{"this"} : std::string{"previous"};
    };
    Service::WaitForNx2Present(
        policy, {1, 10}, {2, 9},
        [&](Service::Nx2Fence fence, bool unless_gpu_waits) {
            trace.calls.push_back(name(fence) + (unless_gpu_waits ? "?" : ""));
            return !(unless_gpu_waits && trace.gpu_waits);
        },
        [&](Service::Nx2Fence fence) {
            REQUIRE(fence.id == 2);
            return trace.previous_ready;
        });
    return trace.calls;
}

}

namespace {

Service::Nx2PresentWait WaitForTitle(u64 program_id) {
    return Service::ChooseNx2PresentWait(std::nullopt, [program_id] { return program_id; });
}

Service::Nx2PresentWait WaitWithOverride(const char* frames_ahead, int& program_id_reads) {
    return Service::ChooseNx2PresentWait(Service::ParseNx2FramesAhead(frames_ahead), [&] {
        ++program_id_reads;
        return Settings::MarioKartWorldProgramId;
    });
}

}

TEST_CASE("Nx2 present wait runs the listed titles a frame ahead", "[nx2_video]") {
    using Service::Nx2PresentWait;
    CHECK(WaitForTitle(Settings::MarioKartWorldProgramId) == Nx2PresentWait::PreviousFrameOnly);
    CHECK(WaitForTitle(Settings::HyruleWarriorsAgeOfImprisonmentProgramId) ==
          Nx2PresentWait::PreviousFrameOnly);
    CHECK(WaitForTitle(0x0400FF500E34A001ULL) == Nx2PresentWait::PreviousFrameOnly);
    CHECK(WaitForTitle(0x0400E95004038001ULL) == Nx2PresentWait::PreviousFrame);
    CHECK(WaitForTitle(0x0100FF500E34A000ULL) == Nx2PresentWait::ThisFrameUnlessGpuWaits);
    CHECK(WaitForTitle(Settings::DonkeyKongBananzaProgramId) ==
          Nx2PresentWait::ThisFrameUnlessGpuWaits);
}

TEST_CASE("Nx2 present wait lets EDEN_NX2_FRAMES_AHEAD override the title", "[nx2_video]") {
    using Service::Nx2PresentWait;
    int program_id_reads = 0;
    CHECK(WaitWithOverride("1", program_id_reads) == Nx2PresentWait::PreviousFrame);
    CHECK(WaitWithOverride("0", program_id_reads) == Nx2PresentWait::ThisFrame);
    CHECK(WaitWithOverride("", program_id_reads) == Nx2PresentWait::ThisFrame);
    CHECK(program_id_reads == 0);
    CHECK(WaitWithOverride(nullptr, program_id_reads) == Nx2PresentWait::PreviousFrameOnly);
    CHECK(program_id_reads == 1);
}

TEST_CASE("Nx2 present wait orders the fence waits per policy", "[nx2_video]") {
    using Service::Nx2PresentWait;
    using Calls = std::vector<std::string>;
    CHECK(RunPresentWait(Nx2PresentWait::ThisFrame, false, true) == Calls{"this"});
    CHECK(RunPresentWait(Nx2PresentWait::PreviousFrameOnly, false, true) == Calls{"previous"});
    CHECK(RunPresentWait(Nx2PresentWait::PreviousFrame, true, false) == Calls{"previous"});
    CHECK(RunPresentWait(Nx2PresentWait::PreviousFrame, false, false) ==
          Calls{"previous", "this"});
    CHECK(RunPresentWait(Nx2PresentWait::ThisFrameUnlessGpuWaits, false, false) ==
          Calls{"this?"});
    CHECK(RunPresentWait(Nx2PresentWait::ThisFrameUnlessGpuWaits, true, true) ==
          Calls{"this?", "previous"});
}

TEST_CASE("Nx2 present picks its wait from the running title", "[nx2_video]") {
    std::ifstream file{std::string{ORCHID_VIDEO_CORE_DIR} + "/../core/hle/service/nx2_gsv.h"};
    REQUIRE(file);
    std::stringstream text;
    text << file.rdbuf();
    CHECK(text.str().find("ChooseNx2PresentWait(frames_ahead,\n"
                          "                                 [this] { return "
                          "system.GetApplicationProcessProgramID(); })") != std::string::npos);
}
