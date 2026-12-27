/**
 *  @file       test_placement_profile.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for the placement profile.
 */

#include "threveal/analysis/placement_profile.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using Catch::Approx;
using threveal::analysis::Placement;
using threveal::analysis::PlacementTime;
using threveal::analysis::ThreadPlacement;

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
