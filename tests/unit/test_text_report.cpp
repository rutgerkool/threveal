/**
 *  @file       test_text_report.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for the plain-text report.
 */

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/placement_profile.hpp"
#include "threveal/core/events.hpp"
#include "threveal/output/text_report.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using threveal::analysis::AnalysisResult;
using threveal::analysis::MigrationTypeStats;
using threveal::analysis::SiblingActivity;
using threveal::analysis::SiblingStats;
using threveal::analysis::ThreadPlacement;
using threveal::analysis::ThreadStatistics;
using threveal::core::MigrationType;
using threveal::output::formatTextReport;
using threveal::output::kMaxReportedThreads;

namespace
{

constexpr std::uint64_t kDuration = 5'010'000'000;

auto makeThread(std::uint32_t tid, std::uint32_t p_to_e, std::uint32_t e_to_p) -> ThreadStatistics
{
    return ThreadStatistics{
        .tid = tid,
        .pid = 1000,
        .comm = "worker-" + std::to_string(tid),
        .total_migrations = p_to_e + e_to_p,
        .p_to_e_migrations = p_to_e,
        .e_to_p_migrations = e_to_p,
        .p_to_p_migrations = 0,
        .e_to_e_migrations = 0,
        .avg_ipc_loss_on_p_to_e = -0.25,
        .avg_ipc_gain_on_e_to_p = 0.5,
        .avg_cache_miss_delta = 0.0,
        .measured_p_to_e_migrations = p_to_e,
        .measured_e_to_p_migrations = e_to_p,
    };
}

auto makeResult(std::vector<ThreadStatistics> threads) -> AnalysisResult
{
    AnalysisResult result{};
    result.total_migrations = 52;
    result.correlated_migrations = 24;
    result.type_stats.push_back(MigrationTypeStats{
        .type = MigrationType::kPToE,
        .count = 12,
        .avg_ipc_delta = -1.0,
        .avg_speed_change = -0.25,
        .avg_cache_miss_delta = 0.031,
        .avg_branch_miss_delta = 0.0,
        .avg_confidence = 0.84,
    });

    result.thread_stats = std::move(threads);
    return result;
}

auto contains(std::string_view text, std::string_view part) -> bool
{
    return text.find(part) != std::string_view::npos;
}

}  // namespace

TEST_CASE("Text report of an empty recording", "[output][text_report]")
{
    auto report = formatTextReport(AnalysisResult{}, kDuration);

    REQUIRE(contains(report, "5.01 s recording"));
    REQUIRE(contains(report, "No migrations were recorded."));
    REQUIRE_FALSE(contains(report, "By migration type"));
    REQUIRE_FALSE(contains(report, "By P-core sibling"));
    REQUIRE_FALSE(contains(report, "Threads with the most migrations"));
    REQUIRE(report.ends_with('\n'));
}

TEST_CASE("Text report shows where the threads ran", "[output][text_report]")
{
    std::vector<ThreadPlacement> placement(2);
    placement[0].tid = 1;
    placement[0].placements[0] = {
        .running_ns = 3'000'000'000, .instructions = 6'000'000'000, .cycles = 9'000'000'000};
    placement[0].placements[1] = {
        .running_ns = 1'000'000'000, .instructions = 2'500'000'000, .cycles = 4'000'000'000};
    placement[1].tid = 2;
    placement[1].placements[0] = {
        .running_ns = 1'000'000'000, .instructions = 2'200'000'000, .cycles = 3'000'000'000};
    placement[1].placements[2] = {
        .running_ns = 1'000'000'000, .instructions = 2'100'000'000, .cycles = 4'000'000'000};

    auto report = formatTextReport(AnalysisResult{}, kDuration, placement);

    REQUIRE(contains(report, "Where the threads ran (all threads together)"));
    REQUIRE(contains(report, "  Placement                     Time   Share   G instr/s"));
    REQUIRE(contains(report, "  E-core                      4.00 s     67%        2.05"));
    REQUIRE(contains(report, "  P-core alone                1.00 s     17%        2.50"));
    REQUIRE(contains(report, "  P-core shared               1.00 s     17%        2.10"));
    REQUIRE_FALSE(contains(report, "sibling unknown"));
}

TEST_CASE("Text report shows where each thread ran", "[output][text_report]")
{
    std::vector<ThreadPlacement> placement(3);
    placement[0].tid = 1;
    placement[0].placements[0].running_ns = 1'000'000'000;
    placement[1].tid = 2;
    placement[1].placements[1].running_ns = 3'000'000'000;
    placement[1].placements[2].running_ns = 1'000'000'000;
    placement[2].tid = 3;
    std::map<std::uint32_t, std::string> names{{2, "worker"}};

    auto report = formatTextReport(AnalysisResult{}, kDuration, placement, names);

    REQUIRE(contains(report,
                     "Where each thread ran (longest running first)\n"
                     "       TID  Name                Time  E-core  P alone  P shared  "
                     "Unknown\n"
                     "         2  worker            4.00 s      0%      75%       25%  "
                     "     0%\n"
                     "         1  -                 1.00 s    100%       0%        0%  "
                     "     0%\n"));
    REQUIRE_FALSE(contains(report, "         3  "));
}

TEST_CASE("Text report lists the threads that ran longest", "[output][text_report]")
{
    std::vector<ThreadPlacement> placement(kMaxReportedThreads + 2);
    for (std::size_t i = 0; i < placement.size(); ++i)
    {
        placement[i].tid = static_cast<std::uint32_t>(100 + i);
        placement[i].placements[0].running_ns = (i + 1) * 1'000'000;
    }

    auto report = formatTextReport(AnalysisResult{}, kDuration, placement);

    REQUIRE(contains(report, "       121  "));
    REQUIRE(contains(report, "       102  "));
    REQUIRE_FALSE(contains(report, "       101  "));
    REQUIRE_FALSE(contains(report, "       100  "));
    REQUIRE(contains(report, "  ... and 2 more threads\n"));
}

TEST_CASE("Text report leaves out where threads ran without a profile", "[output][text_report]")
{
    auto report = formatTextReport(AnalysisResult{}, kDuration);

    REQUIRE_FALSE(contains(report, "Where the threads ran"));
    REQUIRE_FALSE(contains(report, "Where each thread ran"));
}

TEST_CASE("Text report overview and migration types", "[output][text_report]")
{
    auto report = formatTextReport(makeResult({makeThread(1, 3, 1)}), kDuration);

    REQUIRE(contains(report, "52 recorded, 24 correlated with performance samples (46%)"));
    REQUIRE(contains(report,
                     "P→E        12         -25.0%       -1.000            +0.031         0.84"));
    REQUIRE_FALSE(contains(report, "too few to compare"));
}

TEST_CASE("Text report splits cross-type migrations by P-core sibling", "[output][text_report]")
{
    auto result = makeResult({});
    result.sibling_stats.push_back(SiblingStats{
        .type = MigrationType::kPToE,
        .p_core_sibling = SiblingActivity::kIdle,
        .count = 12,
        .avg_ipc_delta = 0.114,
        .avg_speed_change = 0.31,
    });

    result.sibling_stats.push_back(SiblingStats{
        .type = MigrationType::kEToP,
        .p_core_sibling = SiblingActivity::kBusy,
        .count = 5,
        .avg_ipc_delta = -0.21,
        .avg_speed_change = -0.125,
    });

    result.sibling_stats.push_back(SiblingStats{
        .type = MigrationType::kEToP,
        .p_core_sibling = SiblingActivity::kIdle,
        .count = 3,
        .avg_ipc_delta = 0.05,
        .avg_speed_change = std::nullopt,
    });

    auto report = formatTextReport(result, kDuration);

    REQUIRE(contains(report, "By P-core sibling"));
    REQUIRE(contains(report, "P→E   idle         12         +31.0%       +0.114"));
    REQUIRE(contains(report, "E→P   busy          5         -12.5%       -0.210"));
    REQUIRE(contains(report, "E→P   idle         3*              -       +0.050"));
    REQUIRE(contains(report, "  * Fewer than 5 migrations, too few to compare."));
    REQUIRE(report.find("By P-core sibling") > report.find("By migration type"));
}

TEST_CASE("Text report thread table", "[output][text_report]")
{
    SECTION("a thread without a migration type shows a dash for its IPC change")
    {
        auto report = formatTextReport(makeResult({makeThread(7, 0, 2)}), kDuration);

        REQUIRE(contains(report, "worker-7"));
        REQUIRE(contains(report, "        -    +0.500"));
    }

    SECTION("a migration type that was never measured shows a dash for its IPC change")
    {
        auto thread = makeThread(7, 1, 2);
        thread.measured_p_to_e_migrations = 0;
        auto report = formatTextReport(makeResult({thread}), kDuration);

        REQUIRE(contains(report, "        -    +0.500"));
    }

    SECTION("threads beyond the limit are summarized")
    {
        std::vector<ThreadStatistics> threads;
        for (std::uint32_t tid = 1; tid <= kMaxReportedThreads + 5; ++tid)
        {
            threads.push_back(makeThread(tid, 1, 0));
        }

        auto report = formatTextReport(makeResult(threads), kDuration);

        REQUIRE(contains(report, "worker-20 "));
        REQUIRE_FALSE(contains(report, "worker-21 "));
        REQUIRE(contains(report, "... and 5 more threads"));
    }
}
