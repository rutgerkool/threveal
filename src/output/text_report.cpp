/**
 *  @file       text_report.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the plain-text report.
 */

#include "threveal/output/text_report.hpp"

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/recommendation.hpp"
#include "threveal/core/events.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fmt/format.h>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace threveal::output
{

namespace
{

using analysis::AffinityRecommendation;

constexpr double kNsPerSecond = 1e9;
constexpr std::size_t kLineWidth = 80;

/**
 *  Names a recommendation the way a person would say it.
 */
auto describe(AffinityRecommendation recommendation) -> std::string_view
{
    switch (recommendation)
    {
        case AffinityRecommendation::kNone:
            return "No change";
        case AffinityRecommendation::kPinToPCores:
            return "Pin to P-cores";
        case AffinityRecommendation::kPinToECores:
            return "Pin to E-cores";
        case AffinityRecommendation::kReduceMigrations:
            return "Reduce migrations";
        case AffinityRecommendation::kInvestigateFurther:
            return "Investigate further";
    }
    return "Unknown";
}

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

/**
 *  Counts the columns UTF-8 text takes up, so that an arrow counts as one.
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

/**
 *  Appends text word-wrapped to the line width, every line starting with the indent.
 */
void appendWrapped(std::string& out, std::string_view text, std::string_view indent)
{
    std::size_t column = 0;
    std::size_t pos = 0;
    while (pos < text.size())
    {
        auto end = text.find(' ', pos);
        auto word = text.substr(pos, end == std::string_view::npos ? text.size() - pos : end - pos);
        pos = end == std::string_view::npos ? text.size() : end + 1;
        if (word.empty())
        {
            continue;
        }

        auto width = columns(word);
        if (column > 0 && column + 1 + width > kLineWidth)
        {
            out += '\n';
            column = 0;
        }
        if (column == 0)
        {
            out += indent;
            column = columns(indent);
        }
        else
        {
            out += ' ';
            ++column;
        }
        out += word;
        column += width;
    }
    out += '\n';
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
 *  Formats a relative change as a percentage
 */
auto percent(std::optional<double> fraction) -> std::string
{
    constexpr double kPercent = 100.0;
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

void appendRecommendations(std::string& out,
                           std::span<const analysis::ThreadRecommendation> recommendations)
{
    out += "\nRecommendations\n";

    bool any = false;
    for (const auto& recommendation : recommendations)
    {
        if (recommendation.recommendation == AffinityRecommendation::kNone)
        {
            continue;
        }
        fmt::format_to(std::back_inserter(out), "  {} ({}): {}\n", recommendation.tid,
                       recommendation.comm, describe(recommendation.recommendation));
        appendWrapped(out, recommendation.explanation, "    ");
        any = true;
    }

    if (!any)
    {
        out += "  No affinity changes recommended.\n";
    }
}

}  // namespace

auto formatTextReport(const analysis::AnalysisResult& result,
                      std::span<const analysis::ThreadRecommendation> recommendations,
                      std::uint64_t duration_ns) -> std::string
{
    std::string out;
    appendOverview(out, result, duration_ns);
    appendTypeStats(out, result);
    appendSiblingStats(out, result);
    appendThreads(out, result);
    appendRecommendations(out, recommendations);
    return out;
}

}  // namespace threveal::output
