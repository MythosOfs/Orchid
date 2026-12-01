// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/literals.h"
#include "common/memory_detect.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <sys/mman.h>
#endif

using namespace Common::Literals;

TEST_CASE("DescribeHostResources names what a host can run out of", "[common][memory]") {
    using Common::DescribeHostResources;
    // A platform that reports only the process leaves the host and handle parts out.
    REQUIRE(DescribeHostResources({.process_resident = 5_GiB}) == "process 5120 MiB resident");
    REQUIRE(DescribeHostResources({.process_resident = 9_GiB,
                                   .process_commit = 18_GiB,
                                   .host_commit_free = 100_MiB,
                                   .host_commit_limit = 37_GiB,
                                   .host_physical_free = 512_MiB,
                                   .gdi_objects = 9998,
                                   .user_objects = 312,
                                   .handles = 2301}) ==
            "process 9216 MiB resident, 18432 MiB committed; host 100 of 37888 MiB commit free, "
            "512 MiB RAM free; 9998 GDI objects, 312 USER objects, 2301 handles");
}

#if defined(__linux__) || defined(_WIN32)
namespace {
struct FreshPages {
    static constexpr size_t size = 64_MiB;
#ifdef _WIN32
    u8* data =
        static_cast<u8*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    ~FreshPages() {
        VirtualFree(data, 0, MEM_RELEASE);
    }
    bool Mapped() const {
        return data != nullptr;
    }
#else
    u8* data = static_cast<u8*>(
        mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    ~FreshPages() {
        if (Mapped()) {
            munmap(data, size);
        }
    }
    bool Mapped() const {
        return data != MAP_FAILED;
    }
#endif
};
} // namespace

TEST_CASE("QueryHostResources follows the memory the process takes", "[common][memory]") {
    const Common::HostResources before = Common::QueryHostResources();
    REQUIRE(before.process_resident > 1_MiB);

    const FreshPages block;
    REQUIRE(block.Mapped());
    std::memset(block.data, 1, FreshPages::size);
    const Common::HostResources after = Common::QueryHostResources();
    REQUIRE(block.data[FreshPages::size - 1] == 1);
    REQUIRE(after.process_resident >= before.process_resident + 48_MiB);
    REQUIRE(after.process_resident <= before.process_resident + 256_MiB);
#ifdef _WIN32
    REQUIRE(after.process_commit >= before.process_commit + 48_MiB);
    REQUIRE(after.process_commit <= before.process_commit + 256_MiB);
    REQUIRE(after.host_commit_limit > 1_GiB);
    REQUIRE(after.host_commit_free < after.host_commit_limit);
    REQUIRE(after.host_physical_free > 0);
    REQUIRE(after.handles > 0);
#endif
}
#endif
