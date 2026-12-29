/**
 *  @file       text_report.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Plain-text report of an analysis, for reading in a terminal.
 */

#ifndef THREVEAL_OUTPUT_TEXT_REPORT_HPP_
#define THREVEAL_OUTPUT_TEXT_REPORT_HPP_

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/placement_profile.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>

namespace threveal::output
{

/**
 *  Most threads listed in a report's thread table; the rest are summarized in one line.
 */
inline constexpr std::size_t kMaxReportedThreads = 20;

/**
 *  Fewest migrations in a group for the report to treat its averages as comparable.
 */
inline constexpr std::uint32_t kMinComparedMigrations = 5;

/**
 *  Formats an analysis as a plain-text report.
 *
 *  @param      result        The analysis of a recording.
 *  @param      duration_ns   How long the recording lasted.
 *  @param      placement     Where each thread ran.
 *  @param      thread_names  The name of each thread, by thread ID.
 *  @return     The report, ending in a newline.
 */
[[nodiscard]] auto formatTextReport(const analysis::AnalysisResult& result,
                                    std::uint64_t duration_ns,
                                    std::span<const analysis::ThreadPlacement> placement = {},
                                    const std::map<std::uint32_t, std::string>& thread_names = {})
    -> std::string;

}  // namespace threveal::output

#endif  // THREVEAL_OUTPUT_TEXT_REPORT_HPP_
