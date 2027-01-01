/**
 *  @file       text_report.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the plain-text report.
 */

#include "threveal/output/text_report.hpp"

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/placement_profile.hpp"
#include "threveal/core/events.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace threveal::output
{

namespace
{

constexpr double kNsPerSecond = 1e9;
constexpr double kPercent = 100.0;

/**
 *  Formats an average that only exists when at least one migration contributed to it.
 */
auto averageOrDash(double average, std::uint32_t count) -> std::string
{
    if (count == 0)
    {
        return "-";
    }

    return fmt::format("{:+.3f}", average);
}

void appendOverview(std::string& out, const analysis::AnalysisResult& result,
                    std::uint64_t duration_ns)
{
    fmt::format_to(std::back_inserter(out), "Threveal analysis of a {:.2f} s recording\n\n",
                   static_cast<double>(duration_ns) / kNsPerSecond);

    if (result.total_migrations == 0)
    {
        out += "No migrations were recorded.\n";
        return;
    }

    auto correlated_percent = 100.0 * static_cast<double>(result.correlated_migrations) /
                              static_cast<double>(result.total_migrations);
    fmt::format_to(std::back_inserter(out),
                   "Migrations: {} recorded, {} correlated with performance samples ({:.0f}%)\n",
                   result.total_migrations, result.correlated_migrations, correlated_percent);
}

/**
 *  Shows how long all threads together ran in each placement, and how fast.
 */
void appendPlacement(std::string& out, std::span<const analysis::ThreadPlacement> placement)
{
    constexpr std::array<std::string_view, analysis::kPlacementCount> kLabels{
        "E-core", "P-core alone", "P-core shared", "P-core, sibling unknown"};

    std::array<analysis::PlacementTime, analysis::kPlacementCount> totals{};
    std::uint64_t total_ns = 0;
    for (const auto& thread : placement)
    {
        for (std::size_t i = 0; i < totals.size(); ++i)
        {
            const auto& time = thread.placements.at(i);
            totals.at(i).running_ns += time.running_ns;
            totals.at(i).instructions += time.instructions;
            total_ns += time.running_ns;
        }
    }

    if (total_ns == 0)
    {
        return;
    }

    out += "\nWhere the threads ran (all threads together)\n";
    fmt::format_to(std::back_inserter(out), "  {:<24}{:>10}{:>8}{:>12}\n", "Placement", "Time",
                   "Share", "G instr/s");
    for (std::size_t i = 0; i < totals.size(); ++i)
    {
        const auto& time = totals.at(i);
        if (time.running_ns == 0)
        {
            continue;
        }

        auto share =
            kPercent * static_cast<double>(time.running_ns) / static_cast<double>(total_ns);
        auto speed = time.instructionsPerSecond().value_or(0.0) / kNsPerSecond;
        fmt::format_to(std::back_inserter(out), "  {:<24}{:>8.2f} s{:>7.0f}%{:>12.2f}\n",
                       kLabels.at(i), static_cast<double>(time.running_ns) / kNsPerSecond, share,
                       speed);
    }
}

auto runningNs(const analysis::ThreadPlacement& thread) -> std::uint64_t
{
    std::uint64_t total = 0;
    for (const auto& time : thread.placements)
    {
        total += time.running_ns;
    }

    return total;
}

/**
 *  Shows the share of each placement for the threads that ran longest.
 */
void appendThreadPlacement(std::string& out, std::span<const analysis::ThreadPlacement> placement,
                           const std::map<std::uint32_t, std::string>& thread_names)
{
    constexpr std::array<int, analysis::kPlacementCount> kShareWidths{7, 8, 9, 8};

    std::vector<const analysis::ThreadPlacement*> threads;
    for (const auto& thread : placement)
    {
        if (runningNs(thread) > 0)
        {
            threads.push_back(&thread);
        }
    }

    if (threads.empty())
    {
        return;
    }

    std::ranges::stable_sort(threads, std::ranges::greater{},
                             [](const auto* thread)
                             {
                                 return runningNs(*thread);
                             });

    out += "\nWhere each thread ran (longest running first)\n";
    fmt::format_to(std::back_inserter(out), "  {:>8}  {:<16}{:>8}{:>8}{:>9}{:>10}{:>9}\n", "TID",
                   "Name", "Time", "E-core", "P alone", "P shared", "Unknown");
    for (const auto* thread : threads | std::views::take(kMaxReportedThreads))
    {
        auto name = thread_names.find(thread->tid);
        auto total = static_cast<double>(runningNs(*thread));
        fmt::format_to(std::back_inserter(out), "  {:>8}  {:<16}{:>6.2f} s", thread->tid,
                       name == thread_names.end() ? "-" : name->second, total / kNsPerSecond);
        for (std::size_t i = 0; i < analysis::kPlacementCount; ++i)
        {
            auto share =
                kPercent * static_cast<double>(thread->placements.at(i).running_ns) / total;
            fmt::format_to(std::back_inserter(out), "{:>{}.0f}%", share, kShareWidths.at(i));
        }

        out += '\n';
    }

    if (threads.size() > kMaxReportedThreads)
    {
        fmt::format_to(std::back_inserter(out), "  ... and {} more threads\n",
                       threads.size() - kMaxReportedThreads);
    }
}

/**
 *  Formats a relative change as a percentage
 */
auto percent(std::optional<double> fraction) -> std::string
{
    if (!fraction)
    {
        return "-";
    }

    return fmt::format("{:+.1f}%", *fraction * kPercent);
}

/**
 *  Formats a migration count, marked with an asterisk when it is too small to compare.
 */
auto countCell(std::uint32_t count) -> std::string
{
    return (count < kMinComparedMigrations) ? fmt::format("{}*", count) : fmt::format("{}", count);
}

/**
 *  Explains the asterisk below a table, if any of its counts has one.
 */
void appendFewNote(std::string& out, bool any_too_few)
{
    if (any_too_few)
    {
        fmt::format_to(std::back_inserter(out),
                       "  * Fewer than {} migrations, too few to compare.\n",
                       kMinComparedMigrations);
    }
}

void appendTypeStats(std::string& out, const analysis::AnalysisResult& result)
{
    if (result.type_stats.empty())
    {
        return;
    }

    out += "\nBy migration type (migrations with performance samples on both sides)\n";
    fmt::format_to(std::back_inserter(out), "  {:<5} {:>7} {:>14} {:>12} {:>17} {:>12}\n", "Type",
                   "Count", "Speed change", "IPC change", "LLC miss change", "Confidence");
    for (const auto& stats : result.type_stats)
    {
        fmt::format_to(
            std::back_inserter(out), "  {:<5} {:>7} {:>14} {:>+12.3f} {:>+17.3f} {:>12.2f}\n",
            core::toString(stats.type), countCell(stats.count), percent(stats.avg_speed_change),
            stats.avg_ipc_delta, stats.avg_cache_miss_delta, stats.avg_confidence);
    }

    appendFewNote(out, std::ranges::any_of(result.type_stats,
                                           [](const auto& stats)
                                           {
                                               return stats.count < kMinComparedMigrations;
                                           }));
}

/**
 *  Names the activity of a P-core's sibling.
 */
auto describe(analysis::SiblingActivity activity) -> std::string_view
{
    switch (activity)
    {
        case analysis::SiblingActivity::kIdle:
            return "idle";
        case analysis::SiblingActivity::kBusy:
            return "busy";
        case analysis::SiblingActivity::kUnknown:
            break;
    }

    return "unknown";
}

void appendSiblingStats(std::string& out, const analysis::AnalysisResult& result)
{
    if (result.sibling_stats.empty())
    {
        return;
    }

    out += "\nBy P-core sibling (P→E and E→P, was the P-core's other hyper-thread busy?)\n";
    fmt::format_to(std::back_inserter(out), "  {:<5} {:<7} {:>7} {:>14} {:>12}\n", "Type",
                   "Sibling", "Count", "Speed change", "IPC change");
    for (const auto& stats : result.sibling_stats)
    {
        fmt::format_to(std::back_inserter(out), "  {:<5} {:<7} {:>7} {:>14} {:>+12.3f}\n",
                       core::toString(stats.type), describe(stats.p_core_sibling),
                       countCell(stats.count), percent(stats.avg_speed_change),
                       stats.avg_ipc_delta);
    }

    appendFewNote(out, std::ranges::any_of(result.sibling_stats,
                                           [](const auto& stats)
                                           {
                                               return stats.count < kMinComparedMigrations;
                                           }));
}

void appendThreads(std::string& out, const analysis::AnalysisResult& result)
{
    if (result.thread_stats.empty())
    {
        return;
    }

    out += "\nThreads with the most migrations\n";
    fmt::format_to(std::back_inserter(out),
                   "  {:>8}  {:<16} {:>6} {:>5} {:>5} {:>5} {:>5} {:>9} {:>9}\n", "TID", "Name",
                   "Total", "P→E", "E→P", "P→P", "E→E", "ΔIPC P→E", "ΔIPC E→P");

    std::size_t listed = 0;
    for (const auto& stats : result.thread_stats)
    {
        if (listed == kMaxReportedThreads)
        {
            break;
        }

        fmt::format_to(
            std::back_inserter(out), "  {:>8}  {:<16} {:>6} {:>5} {:>5} {:>5} {:>5} {:>9} {:>9}\n",
            stats.tid, stats.comm, stats.total_migrations, stats.p_to_e_migrations,
            stats.e_to_p_migrations, stats.p_to_p_migrations, stats.e_to_e_migrations,
            averageOrDash(stats.avg_ipc_loss_on_p_to_e, stats.measured_p_to_e_migrations),
            averageOrDash(stats.avg_ipc_gain_on_e_to_p, stats.measured_e_to_p_migrations));
        ++listed;
    }

    if (result.thread_stats.size() > listed)
    {
        fmt::format_to(std::back_inserter(out), "  ... and {} more threads\n",
                       result.thread_stats.size() - listed);
    }
}

}  // namespace

auto formatTextReport(const analysis::AnalysisResult& result, std::uint64_t duration_ns,
                      std::span<const analysis::ThreadPlacement> placement,
                      const std::map<std::uint32_t, std::string>& thread_names) -> std::string
{
    std::string out;
    appendOverview(out, result, duration_ns);
    appendPlacement(out, placement);
    appendThreadPlacement(out, placement, thread_names);
    appendTypeStats(out, result);
    appendSiblingStats(out, result);
    appendThreads(out, result);
    return out;
}

}  // namespace threveal::output
