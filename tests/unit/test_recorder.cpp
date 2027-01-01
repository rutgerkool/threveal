/**
 *  @file       test_recorder.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for process recording.
 */

#include "threveal/core/topology.hpp"
#include "threveal/recorder/recorder.hpp"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <pthread.h>
#include <ranges>
#include <stop_token>
#include <string>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "pmu_test_support.hpp"

using threveal::core::TopologyMap;
using threveal::recorder::RecorderError;
using threveal::recorder::RecorderOptions;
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

/**
 *  Keeps the calling thread busy for the given time.
 */
void spin(std::chrono::milliseconds duration)
{
    auto end = std::chrono::steady_clock::now() + duration;
    volatile std::uint64_t iterations = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        iterations = iterations + 1;
    }
}

/**
 *  Runs a workload in a child process and records that process until it exits.
 */
template <typename Workload>
auto recordChild(Workload workload)
{
    pid_t child = fork();
    if (child == 0)
    {
        workload();
        _exit(0);
    }

    std::jthread reaper(
        [child]
        {
            int status = 0;
            waitpid(child, &status, 0);
        });

    std::stop_source stop;
    return recordProcess({.pid = child, .duration = std::chrono::seconds(10)}, stop.get_token());
}

/**
 *  Sums the instructions of each sampled thread.
 */
auto instructionsPerThread(const threveal::storage::Recording& recording)
    -> std::map<std::uint32_t, std::uint64_t>
{
    std::map<std::uint32_t, std::uint64_t> instructions;
    for (const auto& sample : recording.events.allPmuSamples())
    {
        instructions[sample.tid] += sample.instructions;
    }

    return instructions;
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

TEST_CASE("recordProcess samples a busy thread of the recorded process", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    auto recording = recordChild(
        []
        {
            spin(std::chrono::milliseconds(500));
        });

    REQUIRE(recording.has_value());
    auto instructions = instructionsPerThread(*recording);
    REQUIRE(instructions.size() == 1);
    REQUIRE(instructions.begin()->second > 1'000'000);
}

TEST_CASE("recordProcess samples how busy every CPU is", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    constexpr threveal::core::CpuId kBusyCpu = 0;
    auto recording = recordChild(
        []
        {
            ScopedCpuPin pin(kBusyCpu);
            spin(std::chrono::milliseconds(500));
        });

    REQUIRE(recording.has_value());

    std::map<threveal::core::CpuId, std::uint64_t> busy_ns;
    for (const auto& sample : recording->events.allCpuSamples())
    {
        busy_ns[sample.cpu_id] += sample.busy_ns;
    }

    auto cpu_count =
        recording->topology.getPCores().size() + recording->topology.getECores().size();
    REQUIRE(busy_ns.size() == cpu_count);
    REQUIRE(busy_ns[kBusyCpu] > 400'000'000);
}

TEST_CASE("recordProcess samples a thread started during the recording", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    auto recording = recordChild(
        []
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            std::jthread late(
                []
                {
                    spin(std::chrono::milliseconds(300));
                });
        });

    REQUIRE(recording.has_value());
    auto instructions = instructionsPerThread(*recording);
    REQUIRE(instructions.size() == 2);
    REQUIRE(std::ranges::any_of(instructions,
                                [](const auto& thread)
                                {
                                    return thread.second > 1'000'000;
                                }));
}

TEST_CASE("recordProcess samples more threads than the default open-file limit allows",
          "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    constexpr int kThreads = 150;

    rlimit original{};
    REQUIRE(getrlimit(RLIMIT_NOFILE, &original) == 0);
    rlimit common_default = original;
    common_default.rlim_cur = 1024;
    REQUIRE(setrlimit(RLIMIT_NOFILE, &common_default) == 0);

    auto recording = recordChild(
        []
        {
            std::vector<std::jthread> threads;
            for (int i = 0; i < kThreads; ++i)
            {
                threads.emplace_back(
                    []
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));
                    });
            }
        });

    rlimit after{};
    getrlimit(RLIMIT_NOFILE, &after);
    setrlimit(RLIMIT_NOFILE, &original);

    REQUIRE(recording.has_value());
    REQUIRE(instructionsPerThread(*recording).size() == kThreads + 1);
    REQUIRE(after.rlim_cur == 1024);
}

TEST_CASE("recordProcess saves the names of the recorded threads", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    auto recording = recordChild(
        []
        {
            pthread_setname_np(pthread_self(), "threveal-main");
            std::thread worker(
                []
                {
                    pthread_setname_np(pthread_self(), "threveal-work");
                    spin(std::chrono::milliseconds(500));
                });

            spin(std::chrono::milliseconds(500));
            worker.join();
        });

    REQUIRE(recording.has_value());
    auto names = recording->thread_names | std::views::values;
    REQUIRE(recording->thread_names.size() == 2);
    REQUIRE(std::ranges::contains(names, std::string("threveal-main")));
    REQUIRE(std::ranges::contains(names, std::string("threveal-work")));
}

TEST_CASE("recordProcess keeps the name a thread was given later", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    std::atomic<pid_t> renamed_tid{0};
    std::atomic<bool> done{false};
    std::jthread renamed(
        [&]
        {
            pthread_setname_np(pthread_self(), "threveal-early");
            renamed_tid = gettid();
            std::this_thread::sleep_for(std::chrono::seconds(1));
            pthread_setname_np(pthread_self(), "threveal-late");
            while (!done)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

    while (renamed_tid == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::stop_source stop;
    auto recording =
        recordProcess({.pid = getpid(), .duration = std::chrono::seconds(2)}, stop.get_token());
    done = true;

    REQUIRE(recording.has_value());
    auto name = recording->thread_names.find(static_cast<std::uint32_t>(renamed_tid.load()));
    REQUIRE(name != recording->thread_names.end());
    REQUIRE(name->second == "threveal-late");
}

TEST_CASE("recordProcess calls on_ready once", "[recorder]")
{
    if (!canRecord())
    {
        SKIP("Recording requires root and a hybrid CPU");
    }

    int calls = 0;
    RecorderOptions options{.pid = getpid(), .duration = std::chrono::milliseconds(300)};
    options.on_ready = [&]
    {
        ++calls;
    };

    std::stop_source stop;
    auto recording = recordProcess(options, stop.get_token());

    REQUIRE(recording.has_value());
    REQUIRE(calls == 1);
}
