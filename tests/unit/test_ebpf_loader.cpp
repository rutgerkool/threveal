/**
 *  @file       test_ebpf_loader.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for EbpfLoader.
 *
 *  Note: eBPF operations require CAP_BPF or root privileges.
 *  Tests that require privileges will be skipped if permissions are insufficient.
 */

#include "threveal/collection/ebpf_loader.hpp"
#include "threveal/collection/sample_clock.hpp"
#include "threveal/core/types.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "pmu_test_support.hpp"

using threveal::collection::EbpfError;
using threveal::collection::EbpfLoader;
using threveal::collection::sampleTimestampNs;
using threveal::collection::toString;

namespace
{

auto hasEbpfPrivileges() -> bool
{
    return geteuid() == 0;
}

}  // namespace

TEST_CASE("EbpfError toString", "[collection][EbpfError]")
{
    REQUIRE(toString(EbpfError::kOpenFailed) == "failed to open BPF object");
    REQUIRE(toString(EbpfError::kLoadFailed) == "failed to load BPF program");
    REQUIRE(toString(EbpfError::kAttachFailed) == "failed to attach BPF program");
    REQUIRE(toString(EbpfError::kInvalidState) == "BPF program in invalid state");
    REQUIRE(toString(EbpfError::kMapAccessFailed) == "failed to access BPF map");
    REQUIRE(toString(EbpfError::kPermissionDenied) == "permission denied for BPF operations");
}

TEST_CASE("EbpfLoader creation requires privileges", "[collection][EbpfLoader]")
{
    auto loader = EbpfLoader::create();

    if (!hasEbpfPrivileges())
    {
        REQUIRE_FALSE(loader.has_value());
        REQUIRE((loader.error() == EbpfError::kPermissionDenied ||
                 loader.error() == EbpfError::kLoadFailed));
        return;
    }

    REQUIRE(loader.has_value());
    REQUIRE(loader->isValid());
    REQUIRE_FALSE(loader->isAttached());
}

TEST_CASE("EbpfLoader move semantics", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    auto loader1 = EbpfLoader::create();
    REQUIRE(loader1.has_value());
    REQUIRE(loader1->isValid());

    SECTION("move construction")
    {
        EbpfLoader loader2 = std::move(*loader1);
        REQUIRE(loader2.isValid());
        REQUIRE_FALSE(loader1->isValid());
    }

    SECTION("move assignment")
    {
        auto loader2 = EbpfLoader::create();
        REQUIRE(loader2.has_value());

        *loader2 = std::move(*loader1);
        REQUIRE(loader2->isValid());
        REQUIRE_FALSE(loader1->isValid());
    }
}

TEST_CASE("EbpfLoader attach and detach", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    auto loader = EbpfLoader::create();
    REQUIRE(loader.has_value());

    SECTION("attach succeeds")
    {
        auto result = loader->attach();
        REQUIRE(result.has_value());
        REQUIRE(loader->isAttached());
    }

    SECTION("detach after attach")
    {
        REQUIRE(loader->attach().has_value());
        loader->detach();
        REQUIRE_FALSE(loader->isAttached());
    }

    SECTION("double attach is idempotent")
    {
        REQUIRE(loader->attach().has_value());
        REQUIRE(loader->attach().has_value());
        REQUIRE(loader->isAttached());
    }
}

TEST_CASE("EbpfLoader ring buffer fd", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    auto loader = EbpfLoader::create();
    REQUIRE(loader.has_value());

    int fd = loader->ringBufferFd();
    REQUIRE(fd >= 0);
}

TEST_CASE("EbpfLoader measures how long a CPU is busy", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    constexpr threveal::core::CpuId kCpu = 1;
    constexpr auto kBusyFor = std::chrono::milliseconds(200);

    auto loader = EbpfLoader::create();
    REQUIRE(loader.has_value());
    REQUIRE(loader->attach().has_value());

    bool pinned = false;
    std::uint64_t start_ns = 0;
    std::uint64_t end_ns = 0;
    std::optional<std::vector<std::uint64_t>> before;
    std::optional<std::vector<std::uint64_t>> after;
    std::thread worker(
        [&]
        {
            threveal::test::ScopedCpuPin pin(kCpu);
            pinned = pin.pinned();

            start_ns = sampleTimestampNs();
            before = loader->readCpuBusyTimes(start_ns).value_or(std::vector<std::uint64_t>{});
            auto end = std::chrono::steady_clock::now() + kBusyFor;
            while (std::chrono::steady_clock::now() < end)
            {
            }

            end_ns = sampleTimestampNs();
            after = loader->readCpuBusyTimes(end_ns).value_or(std::vector<std::uint64_t>{});
        });

    worker.join();

    REQUIRE(pinned);
    REQUIRE(before->size() > kCpu);
    REQUIRE(after->size() > kCpu);

    auto busy_ns = static_cast<double>(after->at(kCpu) - before->at(kCpu));
    auto elapsed_ns = static_cast<double>(end_ns - start_ns);
    REQUIRE(busy_ns >= 0.99 * elapsed_ns);
    REQUIRE(busy_ns <= elapsed_ns + 1'000'000.0);
}

TEST_CASE("EbpfLoader knows a CPU is busy before it switches tasks", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    constexpr threveal::core::CpuId kCpu = 2;

    bool pinned = false;
    std::atomic<bool> ready = false;
    std::jthread spinner(
        [&](const std::stop_token& stop)
        {
            threveal::test::ScopedCpuPin pin(kCpu);
            pinned = pin.pinned();
            ready = true;
            while (!stop.stop_requested())
            {
            }
        });

    while (!ready)
    {
        std::this_thread::yield();
    }

    auto loader = EbpfLoader::create();
    REQUIRE(loader.has_value());
    REQUIRE(loader->attach().has_value());

    auto start_ns = sampleTimestampNs();
    auto before = loader->readCpuBusyTimes(start_ns);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto end_ns = sampleTimestampNs();
    auto after = loader->readCpuBusyTimes(end_ns);
    spinner.request_stop();
    spinner.join();

    REQUIRE(pinned);
    REQUIRE(before.has_value());
    REQUIRE(after.has_value());
    auto busy_ns = static_cast<double>(after->at(kCpu) - before->at(kCpu));
    REQUIRE(busy_ns >= 0.9 * static_cast<double>(end_ns - start_ns));
}

TEST_CASE("EbpfLoader setTargetPid", "[collection][EbpfLoader]")
{
    if (!hasEbpfPrivileges())
    {
        SKIP("eBPF operations require root privileges");
    }

    auto loader = EbpfLoader::create();
    REQUIRE(loader.has_value());

    SECTION("set valid PID")
    {
        REQUIRE(loader->setTargetPid(1234).has_value());
    }

    SECTION("set zero (capture all)")
    {
        REQUIRE(loader->setTargetPid(0).has_value());
    }
}
