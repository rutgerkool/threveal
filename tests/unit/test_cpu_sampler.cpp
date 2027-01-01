/**
 *  @file       test_cpu_sampler.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for periodic CPU sampling.
 */

#include "threveal/collection/cpu_sampler.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <vector>

using threveal::collection::CpuSampler;
using threveal::core::CpuId;
using threveal::core::CpuSample;

namespace
{

constexpr auto kInterval = std::chrono::milliseconds(1);

}  // namespace

TEST_CASE("CpuSampler needs a reader and a callback", "[collection][CpuSampler]")
{
    std::vector<CpuId> cpus = {0};
    auto reader = [](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
    {
        return std::vector<std::uint64_t>{0};
    };

    REQUIRE_FALSE(CpuSampler::create(cpus, nullptr, [](const CpuSample&) {}, kInterval));
    REQUIRE_FALSE(CpuSampler::create(cpus, reader, nullptr, kInterval));
}

TEST_CASE("CpuSampler only starts when every CPU can be read", "[collection][CpuSampler]")
{
    std::vector<CpuId> cpus = {0, 3};
    auto ignore = [](const CpuSample&) {};

    SECTION("the reading fails")
    {
        auto failing = [](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
        {
            return std::nullopt;
        };

        auto sampler = CpuSampler::create(cpus, failing, ignore, kInterval);
        REQUIRE(sampler.has_value());
        REQUIRE_FALSE(sampler->start());
    }

    SECTION("a CPU is missing from the reading")
    {
        auto short_reading = [](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
        {
            return std::vector<std::uint64_t>{0, 0};
        };

        auto sampler = CpuSampler::create(cpus, short_reading, ignore, kInterval);
        REQUIRE(sampler.has_value());
        REQUIRE_FALSE(sampler->start());
    }

    SECTION("it is already running")
    {
        auto reader = [](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
        {
            return std::vector<std::uint64_t>(4, 0);
        };

        auto sampler = CpuSampler::create(cpus, reader, ignore, kInterval);
        REQUIRE(sampler.has_value());
        REQUIRE(sampler->start());
        REQUIRE_FALSE(sampler->start());
    }
}

TEST_CASE("CpuSampler reports the change since the previous sample", "[collection][CpuSampler]")
{
    std::vector<CpuId> cpus = {0, 2};
    std::atomic<std::uint64_t> readings = 0;
    auto reader = [&readings](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
    {
        auto n = ++readings;
        return std::vector<std::uint64_t>{n * 100, 7, n * 50};
    };

    std::vector<CpuSample> samples;
    auto sampler = CpuSampler::create(
        cpus, reader,
        [&samples](const CpuSample& sample)
        {
            samples.push_back(sample);
        },
        kInterval);
    REQUIRE(sampler.has_value());

    REQUIRE(sampler->start());
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    sampler->stop();

    REQUIRE(samples.size() >= 4);
    for (const auto& sample : samples)
    {
        REQUIRE((sample.cpu_id == 0 || sample.cpu_id == 2));
        REQUIRE(sample.busy_ns == (sample.cpu_id == 0 ? 100 : 50));
    }
}

TEST_CASE("CpuSampler never reports a busy time that goes backwards", "[collection][CpuSampler]")
{
    std::vector<CpuId> cpus = {0};
    std::atomic<std::size_t> readings = 0;
    auto reader = [&readings](std::uint64_t) -> std::optional<std::vector<std::uint64_t>>
    {
        constexpr std::array<std::uint64_t, 3> kBusyTimes = {1000, 900, 1100};
        auto n = std::min<std::size_t>(readings++, kBusyTimes.size() - 1);
        return std::vector<std::uint64_t>{kBusyTimes.at(n)};
    };

    std::vector<CpuSample> samples;
    auto sampler = CpuSampler::create(
        cpus, reader,
        [&samples](const CpuSample& sample)
        {
            samples.push_back(sample);
        },
        kInterval);
    REQUIRE(sampler.has_value());

    REQUIRE(sampler->start());
    while (readings < 3)
    {
        std::this_thread::sleep_for(kInterval);
    }

    sampler->stop();

    REQUIRE(samples.size() >= 2);
    REQUIRE(samples[0].busy_ns == 0);
    REQUIRE(samples[1].busy_ns == 100);
}
