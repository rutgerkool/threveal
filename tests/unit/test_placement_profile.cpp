/**
 *  @file       test_placement_profile.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for the placement profile.
 */

#include "threveal/analysis/event_store.hpp"
#include "threveal/analysis/placement_profile.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>

using Catch::Approx;
using threveal::analysis::EventStore;
using threveal::analysis::Placement;
using threveal::analysis::PlacementTime;
using threveal::analysis::profilePlacement;
using threveal::analysis::ThreadPlacement;
using threveal::core::CpuId;
using threveal::core::CpuSample;
using threveal::core::PmuSample;
using threveal::core::TopologyMap;

namespace
{

constexpr std::uint64_t kMs = 1'000'000;

/**
 *  P-cores 0 and 1 share a core, as do 2 and 3. CPUs 4 and 5 are E-cores.
 */
auto makeTopology() -> TopologyMap
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3};
    std::vector<CpuId> e_cores = {4, 5};
    std::vector<CpuId> core_ids = {0, 0, 4, 4, 8, 9};
    return TopologyMap{p_cores, e_cores, core_ids};
}

/**
 *  Adds a sample of a thread that ran the whole millisecond before it.
 */
void addThreadSample(EventStore& store, std::uint32_t tid, CpuId cpu, std::uint64_t ms)
{
    store.addPmuSample(PmuSample{
        .timestamp_ns = ms * kMs,
        .tid = tid,
        .cpu_id = cpu,
        .instructions = 2'000'000,
        .cycles = 4'000'000,
        .llc_misses = 0,
        .llc_references = 0,
        .branch_misses = 0,
        .running_ns = kMs,
    });
}

/**
 *  Adds a CPU sample every given number of milliseconds, busy for the given share of each.
 */
void addCpuSamples(EventStore& store, CpuId cpu, std::uint64_t to_ms, std::uint64_t every_ms,
                   double busy_share)
{
    for (std::uint64_t ms = 0; ms <= to_ms; ms += every_ms)
    {
        auto busy_ns = static_cast<std::uint64_t>(busy_share * static_cast<double>(every_ms * kMs));
        store.addCpuSample(CpuSample{.timestamp_ns = ms * kMs, .cpu_id = cpu, .busy_ns = busy_ns});
    }
}

/**
 *  Records a thread running on one CPU from 1 to 5 ms, and returns where it ran.
 */
auto placeThreadOn(EventStore& store, CpuId cpu)
{
    for (std::uint64_t ms = 1; ms <= 5; ++ms)
    {
        addThreadSample(store, 42, cpu, ms);
    }

    auto profile = profilePlacement(store, makeTopology());
    REQUIRE(profile.size() == 1);
    REQUIRE(profile[0].tid == 42);
    return profile[0];
}

}  // namespace

TEST_CASE("profilePlacement tells the kind of core a thread ran on", "[analysis][placement]")
{
    EventStore store;

    SECTION("an E-core")
    {
        auto thread = placeThreadOn(store, 4);
        REQUIRE(thread.at(Placement::kECore).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kECore).instructions == 8'000'000);
        REQUIRE(thread.at(Placement::kECore).cycles == 16'000'000);
    }

    SECTION("a P-core with an idle sibling")
    {
        addCpuSamples(store, 1, 6, 1, 0.1);
        auto thread = placeThreadOn(store, 0);
        REQUIRE(thread.at(Placement::kPCoreAlone).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kPCoreShared).running_ns == 0);
    }

    SECTION("a P-core with a busy sibling")
    {
        addCpuSamples(store, 1, 6, 1, 0.9);
        auto thread = placeThreadOn(store, 0);
        REQUIRE(thread.at(Placement::kPCoreShared).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kPCoreAlone).running_ns == 0);
    }

    SECTION("a P-core whose sibling was busy exactly half of the time")
    {
        addCpuSamples(store, 3, 6, 1, 0.5);
        auto thread = placeThreadOn(store, 2);
        REQUIRE(thread.at(Placement::kPCoreShared).running_ns == 4 * kMs);
    }

    SECTION("a P-core whose sibling was not sampled")
    {
        addCpuSamples(store, 3, 6, 1, 0.9);
        auto thread = placeThreadOn(store, 0);
        REQUIRE(thread.at(Placement::kPCoreUnknown).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kECore).running_ns == 0);
    }
}

TEST_CASE("profilePlacement counts the part of a CPU sample that overlaps", "[analysis][placement]")
{
    EventStore store;

    SECTION("a busy sibling")
    {
        addCpuSamples(store, 1, 6, 2, 0.9);
        auto thread = placeThreadOn(store, 0);
        REQUIRE(thread.at(Placement::kPCoreShared).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kPCoreUnknown).running_ns == 0);
    }

    SECTION("a mostly idle sibling")
    {
        addCpuSamples(store, 1, 6, 2, 0.4);
        auto thread = placeThreadOn(store, 0);
        REQUIRE(thread.at(Placement::kPCoreAlone).running_ns == 4 * kMs);
        REQUIRE(thread.at(Placement::kPCoreUnknown).running_ns == 0);
    }
}

TEST_CASE("profilePlacement leaves the sibling unknown when samples cover too little",
          "[analysis][placement]")
{
    EventStore store;
    store.addCpuSample(CpuSample{.timestamp_ns = 0, .cpu_id = 1, .busy_ns = 0});
    store.addCpuSample(CpuSample{.timestamp_ns = 2'200'000, .cpu_id = 1, .busy_ns = 2'200'000});

    auto thread = placeThreadOn(store, 0);

    REQUIRE(thread.at(Placement::kPCoreShared).running_ns == kMs);
    REQUIRE(thread.at(Placement::kPCoreUnknown).running_ns == 3 * kMs);
}

TEST_CASE("profilePlacement keeps threads apart", "[analysis][placement]")
{
    EventStore store;
    for (std::uint64_t ms = 1; ms <= 3; ++ms)
    {
        addThreadSample(store, 7, 4, ms);
        addThreadSample(store, 3, 5, ms);
    }

    auto profile = profilePlacement(store, makeTopology());

    REQUIRE(profile.size() == 2);
    REQUIRE(profile[0].tid == 3);
    REQUIRE(profile[1].tid == 7);
    REQUIRE(profile[0].at(Placement::kECore).running_ns == 2 * kMs);
    REQUIRE(profile[1].at(Placement::kECore).running_ns == 2 * kMs);
}

TEST_CASE("PlacementTime computes instructions per second", "[analysis][placement]")
{
    REQUIRE_FALSE(PlacementTime{}.instructionsPerSecond().has_value());

    PlacementTime time{.running_ns = 500'000, .instructions = 1'000'000, .cycles = 0};
    REQUIRE(time.instructionsPerSecond().value() == Approx(2e9));
}

TEST_CASE("ThreadPlacement keeps the time of each placement apart", "[analysis][placement]")
{
    ThreadPlacement thread{};
    thread.placements[1].running_ns = 10;
    thread.placements[2].running_ns = 20;

    REQUIRE(thread.at(Placement::kECore).running_ns == 0);
    REQUIRE(thread.at(Placement::kPCoreAlone).running_ns == 10);
    REQUIRE(thread.at(Placement::kPCoreShared).running_ns == 20);
    REQUIRE(thread.at(Placement::kPCoreUnknown).running_ns == 0);
}
