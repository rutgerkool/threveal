/**
 *  @file       test_recorder.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for process recording.
 */

#include "threveal/core/topology.hpp"
#include "threveal/recorder/recorder.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "pmu_test_support.hpp"

using threveal::core::TopologyMap;
using threveal::recorder::RecorderError;
using threveal::recorder::recordProcess;
using threveal::test::ScopedCpuPin;

namespace
{

/**
 *  Recording loads an eBPF program and classifies CPUs, so it needs root and a hybrid CPU.
 */
auto canRecord() -> bool
{
    return geteuid() == 0 && TopologyMap::loadFromSysfs().has_value();
}

}  // namespace

TEST_CASE("recordProcess reports a process that does not exist", "[recorder]")
{
    std::stop_source stop;
    auto recording = recordProcess({.pid = 999'999'999, .duration = std::chrono::milliseconds(100)},
                                   stop.get_token());

    REQUIRE(recording.error() == RecorderError::kProcessNotFound);
}

TEST_CASE("recordProcess stops when a stop is requested", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    std::stop_source stop;
    stop.request_stop();
    auto started = std::chrono::steady_clock::now();

    auto recording =
        recordProcess({.pid = getpid(), .duration = std::chrono::seconds(10)}, stop.get_token());

    REQUIRE(recording.has_value());
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
}

TEST_CASE("recordProcess records for the requested duration", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    std::stop_source stop;
    auto recording = recordProcess({.pid = getpid(), .duration = std::chrono::milliseconds(200)},
                                   stop.get_token());

    REQUIRE(recording.has_value());
    REQUIRE(recording->duration_ns >= 200'000'000);
    REQUIRE(recording->duration_ns < 1'000'000'000);
    REQUIRE_FALSE(recording->topology.getPCores().empty());
    REQUIRE_FALSE(recording->topology.getECores().empty());
}

TEST_CASE("recordProcess captures migrations of the recorded process", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }
    if (sysconf(_SC_NPROCESSORS_ONLN) < 2)
    {
        SKIP("Requires at least two CPUs");
    }

    ScopedCpuPin start_pin(0);
    REQUIRE(start_pin.pinned());

    std::stop_source stop;
    std::optional<decltype(recordProcess({}, stop.get_token()))> result;
    std::jthread recorder(
        [&]
        {
            result = recordProcess({.pid = getpid(), .duration = std::chrono::seconds(5)},
                                   stop.get_token());
        });

    // Give the recorder time to load and attach its eBPF program
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    {
        ScopedCpuPin move_pin(1);
        REQUIRE(move_pin.pinned());
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stop.request_stop();
    recorder.join();

    REQUIRE(result.has_value());
    REQUIRE(result->has_value());
    auto migrations = (*result)->events.migrationsForThread(static_cast<std::uint32_t>(gettid()));
    REQUIRE(std::ranges::any_of(migrations,
                                [](const auto& migration)
                                {
                                    return migration.dst_cpu == 1;
                                }));
}

TEST_CASE("recordProcess stops when the recorded process exits", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    pid_t child = fork();
    if (child == 0)
    {
        usleep(200'000);
        _exit(0);
    }
    REQUIRE(child > 0);

    std::jthread reaper(
        [child]
        {
            int status = 0;
            waitpid(child, &status, 0);
        });

    std::stop_source stop;
    auto started = std::chrono::steady_clock::now();
    auto recording =
        recordProcess({.pid = child, .duration = std::chrono::seconds(10)}, stop.get_token());
    reaper.join();

    REQUIRE(recording.has_value());
    REQUIRE(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}
