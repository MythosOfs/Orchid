// SPDX-License-Identifier: GPL-3.0-or-later

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>

namespace {

std::string QueryCacheSource() {
    std::ifstream file{std::string{ORCHID_VIDEO_CORE_DIR} + "/renderer_vulkan/vk_query_cache.cpp"};
    REQUIRE(file);
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

std::string_view MethodBody(std::string_view source, std::string_view signature) {
    const auto begin = source.find(signature);
    REQUIRE(begin != std::string_view::npos);
    const auto end = source.find("\n    }\n", begin);
    REQUIRE(end != std::string_view::npos);
    return source.substr(begin, end - begin);
}

}

TEST_CASE("An outgrown samples query carries its count instead of dropping it",
          "[video_core][query_cache]") {
    const std::string source = QueryCacheSource();
    const auto close = MethodBody(source, "void CloseCounter() override {");
    CHECK(close.find("CarryCurrentQuery();") != std::string_view::npos);
    CHECK(close.find("ResetCounter") == std::string_view::npos);

    const auto carry = MethodBody(source, "void CarryCurrentQuery() {");
    const auto replicate = carry.find("ReplicateCurrentQuery();");
    const auto amend = carry.find("amend_value = accumulation_value;");
    const auto abandon = carry.find("AbandonCurrentQuery();");
    REQUIRE(replicate != std::string_view::npos);
    REQUIRE(amend != std::string_view::npos);
    REQUIRE(abandon != std::string_view::npos);
    CHECK(replicate < amend);
    CHECK(amend < abandon);

    const auto presync = MethodBody(source, "void PresyncWrites() override {");
    CHECK(presync.find("CarryCurrentQuery();") != std::string_view::npos);

    const auto copy = MethodBody(source, "void ReplicateCurrentQuery() {");
    CHECK(copy.find("pending_sync") == std::string_view::npos);
    CHECK(copy.find("SetAccumulationValue(query->value);") != std::string_view::npos);
}
