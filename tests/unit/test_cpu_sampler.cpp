/**
 *  @file       test_cpu_sampler.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for periodic CPU sampling.
 */

#include "threveal/collection/cpu_sampler.hpp"
#include "threveal/core/errors.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "pmu_test_support.hpp"

using threveal::collection::CpuSampler;
using threveal::core::CpuId;
using threveal::core::CpuSample;
using threveal::core::PmuError;
using threveal::test::burnCycles;
using threveal::test::hasPmuAccess;
using threveal::test::ScopedCpuPin;

TEST_CASE("CpuSampler needs a callback", "[collection][CpuSampler]")
{
    std::vector<CpuId> cpus = {0};

    auto sampler = CpuSampler::create(cpus, nullptr, std::chrono::milliseconds(1));

    REQUIRE_FALSE(sampler.has_value());
    REQUIRE(sampler.error() == PmuError::kInvalidState);
}

TEST_CASE("CpuSampler samples the cycles of the threads on a CPU", "[collection][CpuSampler]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    constexpr CpuId kCpu = 0;
    std::vector<CpuId> cpus = {kCpu};
    std::vector<CpuSample> samples;

    auto sampler = CpuSampler::create(
        cpus,
        [&samples](const CpuSample& sample)
        {
            samples.push_back(sample);
        },
        std::chrono::milliseconds(1));
    if (!sampler && sampler.error() == PmuError::kPermissionDenied)
    {
        SKIP("Counting a whole CPU needs root or a perf_event_paranoid of 0 or lower");
    }
    REQUIRE(sampler.has_value());
    REQUIRE(sampler->start().has_value());
    REQUIRE(sampler->start().error() == PmuError::kInvalidState);

    bool pinned = false;
    std::thread worker(
        [&pinned]
        {
            ScopedCpuPin pin(kCpu);
            pinned = pin.pinned();
            for (int i = 0; i < 100; ++i)
            {
                burnCycles();
            }
        });
    worker.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    sampler->stop();
    REQUIRE(pinned);

    REQUIRE(samples.size() >= 2);
    std::uint64_t cycles = 0;
    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        REQUIRE(samples[i].cpu_id == kCpu);
        if (i > 0)
        {
            REQUIRE(samples[i].timestamp_ns > samples[i - 1].timestamp_ns);
        }
        cycles += samples[i].cycles;
    }
    REQUIRE(cycles > 10'000'000);
}
