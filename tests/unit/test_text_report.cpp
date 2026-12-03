/**
 *  @file       test_text_report.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for the plain-text report.
 */

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/recommendation.hpp"
#include "threveal/core/events.hpp"
#include "threveal/output/text_report.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using threveal::analysis::AffinityRecommendation;
using threveal::analysis::AnalysisResult;
using threveal::analysis::MigrationTypeStats;
using threveal::analysis::SiblingActivity;
using threveal::analysis::SiblingStats;
using threveal::analysis::ThreadRecommendation;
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

auto makeRecommendation(std::uint32_t tid, AffinityRecommendation recommendation,
                        std::string explanation) -> ThreadRecommendation
{
    return ThreadRecommendation{
        .tid = tid,
        .pid = 1000,
        .comm = "worker-" + std::to_string(tid),
        .recommendation = recommendation,
        .explanation = std::move(explanation),
        .migration_rate_per_second = 0.0,
        .p_to_e_fraction = 0.0,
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

/**
 *  Splits text into lines, without their newlines.
 */
auto lines(std::string_view text) -> std::vector<std::string_view>
{
    std::vector<std::string_view> result;
    for (std::size_t pos = 0; pos < text.size();)
    {
        auto end = text.find('\n', pos);
        if (end == std::string_view::npos)
        {
            end = text.size();
        }
        result.push_back(text.substr(pos, end - pos));
        pos = end + 1;
    }
    return result;
}

/**
 *  Counts the characters of UTF-8 text, so an arrow counts as one column.
 */
auto columns(std::string_view text) -> std::size_t
{
    return static_cast<std::size_t>(
        std::ranges::count_if(text,
                              [](char byte)
                              {
                                  return (static_cast<unsigned char>(byte) & 0xC0U) != 0x80U;
                              }));
}

}  // namespace

TEST_CASE("Text report of an empty recording", "[output][text_report]")
{
    auto report = formatTextReport(AnalysisResult{}, {}, kDuration);

    REQUIRE(contains(report, "5.01 s recording"));
    REQUIRE(contains(report, "No migrations were recorded."));
    REQUIRE(contains(report, "No affinity changes recommended."));
    REQUIRE_FALSE(contains(report, "By migration type"));
    REQUIRE_FALSE(contains(report, "By P-core sibling"));
    REQUIRE_FALSE(contains(report, "Threads with the most migrations"));
    REQUIRE(report.ends_with('\n'));
}

TEST_CASE("Text report overview and migration types", "[output][text_report]")
{
    auto report = formatTextReport(makeResult({makeThread(1, 3, 1)}), {}, kDuration);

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
    auto report = formatTextReport(result, {}, kDuration);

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
        auto report = formatTextReport(makeResult({makeThread(7, 0, 2)}), {}, kDuration);

        REQUIRE(contains(report, "worker-7"));
        REQUIRE(contains(report, "        -    +0.500"));
    }

    SECTION("a migration type that was never measured shows a dash for its IPC change")
    {
        auto thread = makeThread(7, 1, 2);
        thread.measured_p_to_e_migrations = 0;
        auto report = formatTextReport(makeResult({thread}), {}, kDuration);

        REQUIRE(contains(report, "        -    +0.500"));
    }

    SECTION("threads beyond the limit are summarized")
    {
        std::vector<ThreadStatistics> threads;
        for (std::uint32_t tid = 1; tid <= kMaxReportedThreads + 5; ++tid)
        {
            threads.push_back(makeThread(tid, 1, 0));
        }

        auto report = formatTextReport(makeResult(threads), {}, kDuration);

        REQUIRE(contains(report, "worker-20 "));
        REQUIRE_FALSE(contains(report, "worker-21 "));
        REQUIRE(contains(report, "... and 5 more threads"));
    }
}

TEST_CASE("Text report recommendations", "[output][text_report]")
{
    std::vector<ThreadRecommendation> recommendations = {
        makeRecommendation(1, AffinityRecommendation::kNone, "Nothing to change."),
        makeRecommendation(2, AffinityRecommendation::kPinToPCores, "Loses IPC on P→E moves."),
    };

    auto report = formatTextReport(makeResult({}), recommendations, kDuration);

    REQUIRE(contains(report, "2 (worker-2): Pin to P-cores\n    Loses IPC on P→E moves.\n"));
    REQUIRE_FALSE(contains(report, "worker-1"));
    REQUIRE_FALSE(contains(report, "No affinity changes recommended."));
}

TEST_CASE("Text report wraps long explanations at 80 columns", "[output][text_report]")
{
    std::string explanation;
    for (int i = 0; i < 30; ++i)
    {
        explanation += "word" + std::to_string(i) + " P→E ";
    }
    std::vector<ThreadRecommendation> recommendations = {
        makeRecommendation(3, AffinityRecommendation::kReduceMigrations, explanation),
    };

    auto report = formatTextReport(makeResult({makeThread(3, 1, 1)}), recommendations, kDuration);

    std::size_t widest = 0;
    for (auto line : lines(report))
    {
        REQUIRE(columns(line) <= 80);
        if (line.starts_with("    word"))
        {
            widest = std::max(widest, columns(line));
        }
    }
    REQUIRE(widest >= 75);
    REQUIRE(contains(report, "word0 P→E"));
    REQUIRE(contains(report, "word29 P→E"));
    REQUIRE(contains(report, "\n    word"));
}
