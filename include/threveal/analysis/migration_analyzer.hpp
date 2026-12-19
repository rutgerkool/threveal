/**
 *  @file       migration_analyzer.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Analysis of migration events correlated with PMU performance data.
 */

#ifndef THREVEAL_ANALYSIS_MIGRATION_ANALYZER_HPP_
#define THREVEAL_ANALYSIS_MIGRATION_ANALYZER_HPP_

#include "threveal/analysis/event_store.hpp"
#include "threveal/analysis/time_windows.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace threveal::analysis
{

/**
 *  Whether the hyper-threading sibling of the P-core in a migration ran another thread.
 */
enum class SiblingActivity : std::uint8_t
{
    /**
     *  Not known, because the migration stayed on one core type, was not measured, or the
     *  recording has no physical cores or no samples of the sibling.
     */
    kUnknown,

    /**
     *  The sibling ran less than half as long as the thread while the P-core was measured.
     */
    kIdle,

    /**
     *  The sibling ran at least half as long as the thread while the P-core was measured.
     */
    kBusy,
};

/**
 *  Performance impact of a single migration event.
 */
struct MigrationImpact
{
    /**
     *  The migration event that was analyzed.
     */
    core::MigrationEvent event{};

    /**
     *  Classification of this migration by source and destination core types.
     */
    core::MigrationType type{};

    /**
     *  Change in Instructions Per Cycle across the migration boundary.
     */
    double ipc_delta{};

    /**
     *  Relative change in instructions per second of running time across the migration
     *  boundary, where 0.25 means 25% faster
     */
    std::optional<double> speed_change;

    /**
     *  Change in LLC miss rate across the migration boundary.
     */
    double cache_miss_delta{};

    /**
     *  Change in branch miss rate across the migration boundary.
     */
    double branch_miss_delta{};

    /**
     *  Confidence score for this impact measurement (0.0 to 1.0).
     */
    double confidence{};

    /**
     *  Whether the P-core's sibling ran another thread of the process, for migrations
     *  between a P-core and an E-core.
     */
    SiblingActivity p_core_sibling{};
};

/**
 *  Aggregated statistics for a specific migration type.
 */
struct MigrationTypeStats
{
    /**
     *  The migration type these statistics describe.
     */
    core::MigrationType type{};

    /**
     *  Total number of migrations of this type.
     */
    std::uint32_t count{};

    /**
     *  Average IPC delta across all migrations of this type.
     */
    double avg_ipc_delta{};

    /**
     *  Average speed change across all migrations of this type.
     */
    std::optional<double> avg_speed_change;

    /**
     *  Average LLC miss rate delta across all migrations of this type.
     */
    double avg_cache_miss_delta{};

    /**
     *  Average branch miss rate delta across all migrations of this type.
     */
    double avg_branch_miss_delta{};

    /**
     *  Average confidence score across all migrations of this type.
     */
    double avg_confidence{};
};

/**
 *  Per-thread analysis summary combining migration counts and performance impact.
 */
struct ThreadStatistics
{
    /**
     *  Thread ID.
     */
    std::uint32_t tid;

    /**
     *  Process ID.
     */
    std::uint32_t pid;

    /**
     *  Command name of the thread.
     */
    std::string comm;

    /**
     *  Total number of migrations for this thread.
     */
    std::uint32_t total_migrations;

    /**
     *  Number of P-core to E-core migrations.
     */
    std::uint32_t p_to_e_migrations;

    /**
     *  Number of E-core to P-core migrations.
     */
    std::uint32_t e_to_p_migrations;

    /**
     *  Number of P-core to P-core migrations.
     */
    std::uint32_t p_to_p_migrations;

    /**
     *  Number of E-core to E-core migrations.
     */
    std::uint32_t e_to_e_migrations;

    /**
     *  Average IPC loss observed on P to E migrations.
     */
    double avg_ipc_loss_on_p_to_e;

    /**
     *  Average IPC gain observed on E to P migrations.
     */
    double avg_ipc_gain_on_e_to_p;

    /**
     *  Average LLC miss rate delta across all cross-type migrations.
     */
    double avg_cache_miss_delta;

    /**
     *  Number of P to E migrations measured with enough confidence for the IPC average.
     */
    std::uint32_t measured_p_to_e_migrations;

    /**
     *  Number of E to P migrations measured with enough confidence for the IPC average.
     */
    std::uint32_t measured_e_to_p_migrations;
};

/**
 *  One thread's activity over the recorded time range, window by window.
 */
struct ThreadTimeline
{
    /**
     *  Thread ID.
     */
    std::uint32_t tid;

    /**
     *  Consecutive windows covering the recorded time range.
     */
    std::vector<ThreadWindow> windows;
};

/**
 *  The IPC change of P to E or E to P migrations whose P-core had an idle or a busy sibling.
 */
struct SiblingStats
{
    /**
     *  The migration type, P to E or E to P.
     */
    core::MigrationType type{};

    /**
     *  Whether the P-core's sibling was idle or busy.
     */
    SiblingActivity p_core_sibling{};

    /**
     *  Number of migrations measured with enough confidence.
     */
    std::uint32_t count{};

    /**
     *  Average IPC delta across those migrations.
     */
    double avg_ipc_delta{};

    /**
     *  Average speed change across those migrations.
     */
    std::optional<double> avg_speed_change;
};

/**
 *  Complete analysis results from a profiling session.
 */
struct AnalysisResult
{
    /**
     *  Per-migration performance impact measurements.
     */
    std::vector<MigrationImpact> impacts;

    /**
     *  Aggregated statistics grouped by migration type.
     */
    std::vector<MigrationTypeStats> type_stats;

    /**
     *  Statistics of P to E and E to P migrations by the activity of the P-core's sibling.
     */
    std::vector<SiblingStats> sibling_stats;

    /**
     *  Per-thread analysis summaries.
     */
    std::vector<ThreadStatistics> thread_stats;

    /**
     *  Total number of migrations analyzed.
     */
    std::uint32_t total_migrations;

    /**
     *  Number of migrations that could be correlated with PMU samples.
     */
    std::uint32_t correlated_migrations;

    /**
     *  Per-thread timelines over the recorded time range, ordered by thread ID.
     */
    std::vector<ThreadTimeline> thread_timelines;
};

/**
 *  Analyzes migration events correlated with PMU performance data.
 */
class MigrationAnalyzer
{
  public:
    /**
     *  Maximum time gap in ns between a migration and a PMU sample
     *  for the sample to be considered relevant.
     */
    static constexpr std::uint64_t kDefaultMaxSampleGapNs = 10'000'000;

    /**
     *  Minimum confidence threshold for including an impact in aggregations.
     */
    static constexpr double kDefaultMinConfidence = 0.1;

    /**
     *  Length of each window in the per-thread timelines.
     */
    static constexpr std::uint64_t kDefaultWindowNs = 100'000'000;

    /**
     *  Time measured on each side of a migration to compare performance before and after it.
     */
    static constexpr std::uint64_t kDefaultMeasurementSpanNs = 10'000'000;

    /**
     *  Constructs an analyzer for the given event store and topology.
     *
     *  @param      store     The event store containing migrations and PMU samples.
     *  @param      topology  The CPU topology map for core type classification.
     */
    MigrationAnalyzer(const EventStore& store, const core::TopologyMap& topology) noexcept;

    /**
     *  Runs the full analysis pipeline and returns results.
     *
     *  @return     Complete analysis results.
     */
    [[nodiscard]] auto analyze() const -> AnalysisResult;

    /**
     *  Sets the maximum allowed time gap between a migration and a PMU sample.
     *
     *  @param      gap_ns  Maximum gap in nanoseconds. Samples beyond this
     *                       distance are not used for correlation.
     */
    void setMaxSampleGap(std::uint64_t gap_ns) noexcept;

    /**
     *  Sets the minimum confidence threshold for statistical aggregation.
     *
     *  @param      threshold  Minimum confidence (0.0 to 1.0). Impacts below
     *                          this value are excluded from averages.
     */
    void setMinConfidence(double threshold) noexcept;

    /**
     *  Sets the length of each window in the per-thread timelines.
     *
     *  @param      window_ns  Window length in nanoseconds.
     */
    void setWindowSize(std::uint64_t window_ns) noexcept;

    /**
     *  Sets how much time is measured on each side of a migration.
     *
     *  @param      span_ns  Span in nanoseconds.
     */
    void setMeasurementSpan(std::uint64_t span_ns) noexcept;

  private:
    /**
     *  Computes the performance impact of a single migration event.
     *
     *  @param      migration               The migration event to analyze.
     *  @param      thread_samples          The migrated thread's PMU samples, sorted by
     *                                      timestamp.
     *  @param      thread_migration_times  The times of all the thread's migrations, sorted.
     *  @param      sibling_samples         The CPU samples of the sibling of the migration's
     *                                      P-core.
     *  @return     The computed impact with confidence score.
     */
    [[nodiscard]] auto computeImpact(
        const core::MigrationEvent& migration, std::span<const core::PmuSample> thread_samples,
        std::span<const std::uint64_t> thread_migration_times,
        std::optional<std::span<const core::CpuSample>> sibling_samples) const -> MigrationImpact;

    /**
     *  Calculates a confidence score based on sample proximity to the migration.
     *
     *  @param      gap_before_ns  Time between pre-migration sample and migration.
     *  @param      gap_after_ns   Time between migration and post-migration sample.
     *  @return     Confidence score between 0.0 and 1.0.
     */
    [[nodiscard]] auto calculateConfidence(std::uint64_t gap_before_ns,
                                           std::uint64_t gap_after_ns) const noexcept -> double;

    /**
     *  Aggregates per-migration impacts into per-type statistics.
     *
     *  @param      impacts  The per-migration impact measurements.
     *  @return     Statistics grouped by migration type.
     */
    [[nodiscard]] auto aggregateByType(const std::vector<MigrationImpact>& impacts) const
        -> std::vector<MigrationTypeStats>;

    /**
     *  Aggregates per-migration impacts into per-thread statistics.
     *
     *  @param      impacts  The per-migration impact measurements.
     *  @return     Statistics grouped by thread ID.
     */
    [[nodiscard]] auto aggregateByThread(const std::vector<MigrationImpact>& impacts) const
        -> std::vector<ThreadStatistics>;

    const EventStore* store_;
    const core::TopologyMap* topology_;
    std::uint64_t max_sample_gap_ns_{kDefaultMaxSampleGapNs};
    double min_confidence_{kDefaultMinConfidence};
    std::uint64_t window_ns_{kDefaultWindowNs};
    std::uint64_t measurement_span_ns_{kDefaultMeasurementSpanNs};
};

}  // namespace threveal::analysis

#endif  // THREVEAL_ANALYSIS_MIGRATION_ANALYZER_HPP_
