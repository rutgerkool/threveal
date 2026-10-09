/**
 *  @file       test_recommendation.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for RecommendationEngine.
 */

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/recommendation.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstdint>
#include <string>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using threveal::analysis::AffinityRecommendation;
using threveal::analysis::RecommendationEngine;
using threveal::analysis::ThreadStatistics;

namespace
{

/// Builds a ThreadStatistics with all fields explicitly set.
auto makeStats(std::uint32_t tid, std::uint32_t total, std::uint32_t p_to_e, std::uint32_t e_to_p,
               std::uint32_t p_to_p, std::uint32_t e_to_e, double avg_ipc_loss_p_to_e = 0.0,
               double avg_ipc_gain_e_to_p = 0.0, double avg_cache_delta = 0.0) -> ThreadStatistics
{
    ThreadStatistics s{};
    s.tid = tid;
    s.pid = tid;
    s.comm = "thread_" + std::to_string(tid);
    s.total_migrations = total;
    s.p_to_e_migrations = p_to_e;
    s.e_to_p_migrations = e_to_p;
    s.p_to_p_migrations = p_to_p;
    s.e_to_e_migrations = e_to_e;
    s.avg_ipc_loss_on_p_to_e = avg_ipc_loss_p_to_e;
    s.avg_ipc_gain_on_e_to_p = avg_ipc_gain_e_to_p;
    s.avg_cache_miss_delta = avg_cache_delta;
    return s;
}

constexpr std::uint64_t kOneSecondNs = 1'000'000'000ULL;

}  // namespace

TEST_CASE("RecommendationEngine with empty input returns empty output",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);
    auto results = engine.analyze({});
    REQUIRE(results.empty());
}

TEST_CASE("RecommendationEngine returns kNone for thread with too few migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 4, 2, 0, 2, 0, -0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results.size() == 1);
    REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
    REQUIRE_FALSE(results[0].explanation.empty());
}

TEST_CASE("RecommendationEngine uses configurable minimum migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);
    engine.setMinMigrations(10);

    auto stats = makeStats(42, 8, 5, 0, 3, 0, -0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
}

TEST_CASE("RecommendationEngine recommends kPinToPCores for high P→E fraction with IPC loss",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 5, 0, 5, 0, -0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToPCores);
    REQUIRE_FALSE(results[0].explanation.empty());
    REQUIRE(results[0].p_to_e_fraction == Catch::Approx(0.5));
}

TEST_CASE("RecommendationEngine does NOT recommend kPinToPCores when IPC loss is small",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 5, 0, 5, 0, -0.05);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation != AffinityRecommendation::kPinToPCores);
}

TEST_CASE("RecommendationEngine does NOT recommend kPinToPCores when P→E fraction is low",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 1, 0, 9, 0, -0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation != AffinityRecommendation::kPinToPCores);
}

TEST_CASE("RecommendationEngine respects custom IPC loss threshold",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);
    engine.setIpcLossThreshold(-0.30);

    auto stats = makeStats(42, 10, 5, 0, 5, 0, -0.20);

    auto results = engine.analyze({stats});
    REQUIRE(results[0].recommendation != AffinityRecommendation::kPinToPCores);

    stats.avg_ipc_loss_on_p_to_e = -0.40;
    results = engine.analyze({stats});
    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToPCores);
}

TEST_CASE("RecommendationEngine recommends kReduceMigrations for very high migration rate",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 200, 0, 0, 200, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kReduceMigrations);
    REQUIRE(results[0].migration_rate_per_second == Catch::Approx(200.0));
}

TEST_CASE("RecommendationEngine respects custom high migration rate threshold",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);
    engine.setHighMigrationRate(50.0);

    auto stats = makeStats(42, 60, 0, 0, 60, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kReduceMigrations);
}

TEST_CASE("RecommendationEngine computes migration rate correctly",
          "[analysis][RecommendationEngine]")
{
    constexpr std::uint64_t kHalfSecondNs = 500'000'000ULL;
    RecommendationEngine engine(kHalfSecondNs);

    auto stats = makeStats(42, 50, 0, 0, 50, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].migration_rate_per_second == Catch::Approx(100.0));
}

TEST_CASE("RecommendationEngine handles zero profiling duration without crashing",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(0);

    auto stats = makeStats(42, 10, 0, 0, 10, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].migration_rate_per_second == Catch::Approx(0.0));
    REQUIRE_FALSE(results[0].explanation.empty());
}

TEST_CASE("RecommendationEngine recommends kPinToECores when thread is mostly on E-cores",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 2, 3, 0, 5, 0.0, 0.02);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToECores);
    REQUIRE_FALSE(results[0].explanation.empty());
}

TEST_CASE("RecommendationEngine does NOT recommend kPinToECores when P-cores give significant gain",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 2, 3, 0, 5, 0.0, 0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation != AffinityRecommendation::kPinToECores);
}

TEST_CASE("RecommendationEngine does NOT recommend kPinToECores when E-core fraction is low",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 2, 0, 8, 0, 0.0, 0.0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation != AffinityRecommendation::kPinToECores);
}

TEST_CASE("RecommendationEngine recommends kInvestigateFurther for ambiguous cross-type activity",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 3, 3, 4, 0, -0.05, 0.05);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kInvestigateFurther);
    REQUIRE_FALSE(results[0].explanation.empty());
}

TEST_CASE("RecommendationEngine does not judge too few cross-type migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    SECTION("one migration each way")
    {
        auto results = engine.analyze({makeStats(42, 10, 1, 1, 8, 0, -0.05, 0.05)});

        REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
        REQUIRE(results[0].explanation.find("too few") != std::string::npos);
    }

    SECTION("one fewer than the minimum")
    {
        auto results = engine.analyze({makeStats(42, 10, 2, 2, 6, 0, -0.05, 0.05)});

        REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
    }
}

TEST_CASE("RecommendationEngine does not pin with too few cross-type migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    SECTION("P-cores")
    {
        auto result = engine.analyze({makeStats(42, 10, 4, 0, 6, 0, -0.5)})[0];

        REQUIRE(result.recommendation == AffinityRecommendation::kNone);
        REQUIRE_THAT(result.explanation, ContainsSubstring("too few"));
    }

    SECTION("E-cores")
    {
        auto result = engine.analyze({makeStats(42, 10, 2, 2, 0, 6, 0.0, 0.02)})[0];

        REQUIRE(result.recommendation == AffinityRecommendation::kNone);
        REQUIRE_THAT(result.explanation, ContainsSubstring("too few"));
    }
}

TEST_CASE("RecommendationEngine returns kNone for clean P-only profile",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 0, 0, 10, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
    REQUIRE_FALSE(results[0].explanation.empty());
}

TEST_CASE("RecommendationEngine returns kNone for clean E-only profile",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 0, 0, 0, 10);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
}

TEST_CASE("RecommendationEngine processes multiple threads independently",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    std::vector<ThreadStatistics> stats = {
        makeStats(1, 10, 5, 0, 5, 0, -0.5),
        makeStats(2, 10, 0, 0, 10, 0),
        makeStats(3, 2, 1, 0, 1, 0),
    };

    auto results = engine.analyze(stats);

    REQUIRE(results.size() == 3);
    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToPCores);
    REQUIRE(results[1].recommendation == AffinityRecommendation::kNone);
    REQUIRE(results[2].recommendation == AffinityRecommendation::kNone);
}

TEST_CASE("RecommendationEngine always provides a non-empty explanation",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    std::vector<ThreadStatistics> all_cases = {
        makeStats(1, 2, 1, 0, 1, 0),
        makeStats(2, 10, 5, 0, 5, 0, -0.5),
        makeStats(3, 200, 0, 0, 200, 0),
        makeStats(4, 10, 2, 2, 0, 6, 0.0, 0.02),
        makeStats(5, 10, 1, 1, 8, 0, -0.05, 0.05),
        makeStats(6, 10, 0, 0, 10, 0),
    };

    auto results = engine.analyze(all_cases);

    for (const auto& r : results)
    {
        INFO("tid=" << r.tid << " rec=" << static_cast<int>(r.recommendation));
        REQUIRE_FALSE(r.explanation.empty());
    }
}

TEST_CASE("RecommendationEngine analyzes a thread with exactly the minimum migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 5, 5, 0, 0, 0, -0.5);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToPCores);
}

TEST_CASE("RecommendationEngine thresholds behave correctly at their boundaries",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    SECTION("P to E fraction exactly at threshold pins to P-cores")
    {
        auto stats = makeStats(42, 10, 3, 2, 5, 0, -0.5);
        REQUIRE(engine.analyze({stats})[0].recommendation == AffinityRecommendation::kPinToPCores);
    }

    SECTION("IPC loss exactly at threshold does not pin to P-cores")
    {
        auto stats = makeStats(42, 10, 5, 0, 5, 0, -0.10);
        REQUIRE(engine.analyze({stats})[0].recommendation != AffinityRecommendation::kPinToPCores);
    }

    SECTION("Migration rate exactly at threshold recommends reducing migrations")
    {
        auto stats = makeStats(42, 100, 0, 0, 100, 0);
        REQUIRE(engine.analyze({stats})[0].recommendation ==
                AffinityRecommendation::kReduceMigrations);
    }

    SECTION("E-core fraction exactly at threshold does not pin to E-cores")
    {
        auto stats = makeStats(42, 10, 2, 3, 2, 3, 0.0, 0.02);
        REQUIRE(engine.analyze({stats})[0].recommendation != AffinityRecommendation::kPinToECores);
    }

    SECTION("IPC gain exactly at threshold does not pin to E-cores")
    {
        auto stats = makeStats(42, 10, 2, 3, 0, 5, 0.0, 0.10);
        REQUIRE(engine.analyze({stats})[0].recommendation != AffinityRecommendation::kPinToECores);
    }
}

TEST_CASE("RecommendationEngine counts P to E migrations as E-core activity",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    // E to E alone is 40%, only with the P to E arrivals does it pass 50%
    auto stats = makeStats(42, 10, 2, 3, 1, 4, 0.0, 0.02);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kPinToECores);
}

TEST_CASE("RecommendationEngine counts E to P migrations as cross-type activity",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto stats = makeStats(42, 10, 0, 5, 5, 0);
    auto results = engine.analyze({stats});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kInvestigateFurther);
}

TEST_CASE("RecommendationEngine applies rules in priority order",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    SECTION("P-core pinning takes priority over reducing migrations")
    {
        auto stats = makeStats(42, 200, 100, 0, 100, 0, -0.5);
        REQUIRE(engine.analyze({stats})[0].recommendation == AffinityRecommendation::kPinToPCores);
    }

    SECTION("Reducing migrations takes priority over E-core pinning")
    {
        auto stats = makeStats(42, 200, 40, 40, 0, 120, 0.0, 0.02);
        REQUIRE(engine.analyze({stats})[0].recommendation ==
                AffinityRecommendation::kReduceMigrations);
    }
}

TEST_CASE("RecommendationEngine explanations report the measured values",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    SECTION("P-core pinning reports IPC loss and P to E share")
    {
        auto result = engine.analyze({makeStats(42, 10, 5, 0, 5, 0, -0.5)})[0];
        REQUIRE_THAT(result.explanation, ContainsSubstring("-0.50"));
        REQUIRE_THAT(result.explanation, ContainsSubstring("50%"));
    }

    SECTION("Reducing migrations reports the migration rate")
    {
        auto result = engine.analyze({makeStats(42, 200, 0, 0, 200, 0)})[0];
        REQUIRE_THAT(result.explanation, ContainsSubstring("200 migrations/second"));
    }

    SECTION("E-core pinning reports E-core share and IPC gain")
    {
        auto result = engine.analyze({makeStats(42, 10, 3, 2, 0, 5, 0.0, 0.02)})[0];
        REQUIRE_THAT(result.explanation, ContainsSubstring("80%"));
        REQUIRE_THAT(result.explanation, ContainsSubstring("gains only 0.02 IPC"));
    }

    SECTION("E-core pinning reports a loss on P-cores as a loss")
    {
        auto result = engine.analyze({makeStats(42, 10, 3, 2, 0, 5, 0.0, -0.13)})[0];
        REQUIRE(result.recommendation == AffinityRecommendation::kPinToECores);
        REQUIRE_THAT(result.explanation, ContainsSubstring("loses 0.13 IPC"));
        REQUIRE_THAT(result.explanation, !ContainsSubstring("-0.13"));
    }

    SECTION("Investigating further reports the cross-type counts")
    {
        auto result = engine.analyze({makeStats(42, 10, 2, 3, 5, 0)})[0];
        REQUIRE(result.recommendation == AffinityRecommendation::kInvestigateFurther);
        REQUIRE_THAT(result.explanation, ContainsSubstring("P→E: 2, E→P: 3"));
    }
}

TEST_CASE("RecommendationEngine results carry the thread identity",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto results = engine.analyze({makeStats(42, 10, 0, 0, 10, 0)});

    REQUIRE(results[0].tid == 42);
    REQUIRE(results[0].pid == 42);
    REQUIRE(results[0].comm == "thread_42");
}

TEST_CASE("RecommendationEngine reports zero fractions for a thread without migrations",
          "[analysis][RecommendationEngine]")
{
    RecommendationEngine engine(kOneSecondNs);

    auto results = engine.analyze({makeStats(42, 0, 0, 0, 0, 0)});

    REQUIRE(results[0].recommendation == AffinityRecommendation::kNone);
    REQUIRE(results[0].p_to_e_fraction == 0.0);
    REQUIRE(results[0].migration_rate_per_second == 0.0);
}

TEST_CASE("toString(AffinityRecommendation) returns correct labels",
          "[analysis][RecommendationEngine]")
{
    REQUIRE(threveal::analysis::toString(AffinityRecommendation::kNone) == "None");
    REQUIRE(threveal::analysis::toString(AffinityRecommendation::kPinToPCores) == "PinToPCores");
    REQUIRE(threveal::analysis::toString(AffinityRecommendation::kPinToECores) == "PinToECores");
    REQUIRE(threveal::analysis::toString(AffinityRecommendation::kReduceMigrations) ==
            "ReduceMigrations");
    REQUIRE(threveal::analysis::toString(AffinityRecommendation::kInvestigateFurther) ==
            "InvestigateFurther");
}
