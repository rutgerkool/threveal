/**
 *  @file       migration_analyzer.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of migration-PMU correlation analysis.
 */

#include "threveal/analysis/migration_analyzer.hpp"

#include "threveal/analysis/event_store.hpp"
#include "threveal/analysis/time_windows.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace threveal::analysis
{

namespace
{

/**
 *  Builds an impact for a migration that could not be correlated with PMU data.
 *
 *  @param      migration  The migration event.
 *  @param      type       The classified migration type.
 *  @return     An impact with zero deltas and zero confidence.
 */
[[nodiscard]] auto makeUncorrelatedImpact(const core::MigrationEvent& migration,
                                          core::MigrationType type) -> MigrationImpact
{
    return MigrationImpact{
        .event = migration,
        .type = type,
        .ipc_delta = 0.0,
        .speed_change = std::nullopt,
        .cache_miss_delta = 0.0,
        .branch_miss_delta = 0.0,
        .confidence = 0.0,
        .p_core_sibling = SiblingActivity::kUnknown,
    };
}

/**
 *  PMU samples grouped per thread, each thread's samples in time order.
 */
using SamplesByThread = std::unordered_map<std::uint32_t, std::vector<core::PmuSample>>;

/**
 *  Groups time-ordered PMU samples by thread.
 */
auto groupSamplesByThread(std::span<const core::PmuSample> samples) -> SamplesByThread
{
    SamplesByThread by_thread;
    for (const auto& sample : samples)
    {
        by_thread[sample.tid].push_back(sample);
    }
    return by_thread;
}

/**
 *  Returns the samples of one thread, or an empty span if it has none.
 */
auto samplesOf(const SamplesByThread& by_thread, std::uint32_t tid)
    -> std::span<const core::PmuSample>
{
    auto it = by_thread.find(tid);
    if (it == by_thread.end())
    {
        return {};
    }
    return it->second;
}

/**
 *  CPU samples grouped per CPU, each CPU's samples in time order.
 */
using SamplesByCpu = std::unordered_map<core::CpuId, std::vector<core::CpuSample>>;

/**
 *  Groups time-ordered CPU samples by their CPU.
 */
auto groupSamplesByCpu(std::span<const core::CpuSample> samples) -> SamplesByCpu
{
    SamplesByCpu by_cpu;
    for (const auto& sample : samples)
    {
        by_cpu[sample.cpu_id].push_back(sample);
    }
    return by_cpu;
}

/**
 *  Returns the hyper-threading sibling of a CPU, if it has one.
 */
auto smtSiblingOf(const core::TopologyMap& topology, core::CpuId cpu) -> std::optional<core::CpuId>
{
    auto cpu_count = static_cast<core::CpuId>(topology.getPhysicalCoreIds().size());
    for (core::CpuId other = 0; other < cpu_count; ++other)
    {
        if (topology.isSmtSibling(cpu, other))
        {
            return other;
        }
    }
    return std::nullopt;
}

/**
 *  Returns the samples of the sibling of the P-core a migration leaves or moves to
 */
auto pCoreSiblingSamples(const core::MigrationEvent& migration, const core::TopologyMap& topology,
                         const SamplesByCpu& by_cpu)
    -> std::optional<std::span<const core::CpuSample>>
{
    auto type = core::classifyMigration(migration, topology);
    if (type != core::MigrationType::kPToE && type != core::MigrationType::kEToP)
    {
        return std::nullopt;
    }

    auto p_core = (type == core::MigrationType::kPToE) ? migration.src_cpu : migration.dst_cpu;
    auto sibling = smtSiblingOf(topology, p_core);
    if (!sibling)
    {
        return std::nullopt;
    }

    auto it = by_cpu.find(*sibling);
    if (it == by_cpu.end())
    {
        return std::span<const core::CpuSample>{};
    }
    return std::span<const core::CpuSample>{it->second};
}

/**
 *  Averages speed changes as the geometric mean of their speed ratios, so that twice as fast
 *  and half as fast cancel out.
 */
class SpeedChangeMean
{
  public:
    void add(std::optional<double> change) noexcept
    {
        if (change)
        {
            log_ratio_sum_ += std::log1p(*change);
            ++count_;
        }
    }

    [[nodiscard]] auto value() const noexcept -> std::optional<double>
    {
        if (count_ == 0)
        {
            return std::nullopt;
        }
        return std::expm1(log_ratio_sum_ / static_cast<double>(count_));
    }

  private:
    double log_ratio_sum_ = 0.0;
    std::uint32_t count_ = 0;
};

/**
 * Aggregates the IPC changes of P to E and E to P migrations by the activity of the P-core's
 * sibling
 */
auto aggregateBySibling(std::span<const MigrationImpact> impacts, double min_confidence)
    -> std::vector<SiblingStats>
{
    std::vector<SiblingStats> result;
    for (auto type : {core::MigrationType::kPToE, core::MigrationType::kEToP})
    {
        for (auto activity : {SiblingActivity::kIdle, SiblingActivity::kBusy})
        {
            SiblingStats stats{.type = type,
                               .p_core_sibling = activity,
                               .count = 0,
                               .avg_ipc_delta = 0.0,
                               .avg_speed_change = std::nullopt};
            double ipc_sum = 0.0;
            SpeedChangeMean speed;
            for (const auto& impact : impacts)
            {
                if (impact.type == type && impact.p_core_sibling == activity &&
                    impact.confidence >= min_confidence)
                {
                    ++stats.count;
                    ipc_sum += impact.ipc_delta;
                    speed.add(impact.speed_change);
                }
            }
            if (stats.count > 0)
            {
                stats.avg_ipc_delta = ipc_sum / static_cast<double>(stats.count);
                stats.avg_speed_change = speed.value();
                result.push_back(stats);
            }
        }
    }
    return result;
}

/**
 *  Migration times grouped per thread, each thread's times in increasing order.
 */
using MigrationTimesByThread = std::unordered_map<std::uint32_t, std::vector<std::uint64_t>>;

/**
 *  Groups the times of time-ordered migrations by thread.
 */
auto groupMigrationTimesByThread(std::span<const core::MigrationEvent> migrations)
    -> MigrationTimesByThread
{
    MigrationTimesByThread by_thread;
    for (const auto& migration : migrations)
    {
        by_thread[migration.tid].push_back(migration.timestamp_ns);
    }
    return by_thread;
}

/**
 *  Returns the migration times of one thread, or an empty span if it has none.
 */
auto migrationTimesOf(const MigrationTimesByThread& by_thread, std::uint32_t tid)
    -> std::span<const std::uint64_t>
{
    auto it = by_thread.find(tid);
    if (it == by_thread.end())
    {
        return {};
    }
    return it->second;
}

/**
 *  How far the measurement on each side of a migration may reach.
 */
struct MeasurementLimits
{
    std::uint64_t span_ns;
    std::uint64_t previous_migration_ns;
    std::uint64_t next_migration_ns;
};

/**
 *  Returns the limits for measuring around a migration of a thread at a point in time.
 */
auto measurementLimits(std::span<const std::uint64_t> migration_times, std::uint64_t time_ns,
                       std::uint64_t span_ns) -> MeasurementLimits
{
    auto previous = std::ranges::lower_bound(migration_times, time_ns);
    auto next = std::ranges::upper_bound(migration_times, time_ns);
    return MeasurementLimits{
        .span_ns = span_ns,
        .previous_migration_ns = (previous == migration_times.begin()) ? 0 : *std::prev(previous),
        .next_migration_ns =
            (next == migration_times.end()) ? std::numeric_limits<std::uint64_t>::max() : *next,
    };
}

/**
 *  The counters measured on one side of a migration.
 */
struct MeasuredSide
{
    std::uint64_t start_ns;
    std::uint64_t end_ns;
    core::PmuSample totals;
};

/**
 *  Sums the counters of consecutive samples.
 */
auto sumCounters(std::span<const core::PmuSample> samples) -> core::PmuSample
{
    core::PmuSample totals{};
    for (const auto& sample : samples)
    {
        totals.instructions += sample.instructions;
        totals.cycles += sample.cycles;
        totals.llc_misses += sample.llc_misses;
        totals.llc_references += sample.llc_references;
        totals.branch_misses += sample.branch_misses;
        totals.running_ns += sample.running_ns;
    }
    return totals;
}

/**
 *  Measures the intervals before a migration.
 */
auto measureBefore(std::span<const core::PmuSample> samples, std::uint64_t time_ns,
                   const MeasurementLimits& limits) -> std::optional<MeasuredSide>
{
    auto end = std::ranges::upper_bound(samples, time_ns, {}, &core::PmuSample::timestamp_ns);
    if (end == samples.begin())
    {
        return std::nullopt;
    }

    auto last = std::prev(end);
    auto edge_ns = last->timestamp_ns;
    auto span_start_ns = (edge_ns > limits.span_ns) ? edge_ns - limits.span_ns : 0;
    auto earliest_start_ns = std::max(span_start_ns, limits.previous_migration_ns);

    auto leaves_run = [&](const core::PmuSample& sample)
    {
        return sample.timestamp_ns < earliest_start_ns || sample.cpu_id != last->cpu_id;
    };
    auto run_start = std::find_if(std::make_reverse_iterator(last),
                                  std::make_reverse_iterator(samples.begin()), leaves_run)
                         .base();
    auto first = (run_start == last) ? last : std::next(run_start);
    auto start_ns =
        (first == samples.begin()) ? first->timestamp_ns : std::prev(first)->timestamp_ns;

    return MeasuredSide{
        .start_ns = start_ns, .end_ns = edge_ns, .totals = sumCounters({first, end})};
}

/**
 *  Measures the intervals after a migration.
 */
auto measureAfter(std::span<const core::PmuSample> samples, std::uint64_t time_ns,
                  const MeasurementLimits& limits) -> std::optional<MeasuredSide>
{
    auto boundary = std::ranges::lower_bound(samples, time_ns, {}, &core::PmuSample::timestamp_ns);
    if (boundary == samples.end() || std::next(boundary) == samples.end())
    {
        return std::nullopt;
    }

    auto first = std::next(boundary);
    auto edge_ns = boundary->timestamp_ns;
    auto max_span_ns = std::numeric_limits<std::uint64_t>::max() - edge_ns;
    auto span_end_ns = edge_ns + std::min(limits.span_ns, max_span_ns);
    auto latest_end_ns = std::min(span_end_ns, limits.next_migration_ns);

    auto end = std::find_if(std::next(first), samples.end(),
                            [&](const core::PmuSample& sample)
                            {
                                return sample.timestamp_ns > latest_end_ns ||
                                       sample.cpu_id != first->cpu_id;
                            });

    return MeasuredSide{.start_ns = edge_ns,
                        .end_ns = std::prev(end)->timestamp_ns,
                        .totals = sumCounters({first, end})};
}

/**
 *  Tells whether the sibling of a P-core was busy while a thread was measured on it.
 */
auto siblingActivity(std::span<const core::CpuSample> sibling_samples, const MeasuredSide& side)
    -> SiblingActivity
{
    constexpr double kBusyShare = 0.5;

    auto first = std::ranges::upper_bound(sibling_samples, side.start_ns, {},
                                          &core::CpuSample::timestamp_ns);
    auto last =
        std::ranges::upper_bound(sibling_samples, side.end_ns, {}, &core::CpuSample::timestamp_ns);
    if (first == last || side.totals.cycles == 0)
    {
        return SiblingActivity::kUnknown;
    }

    std::uint64_t sibling_cycles = 0;
    for (const auto& sample : std::ranges::subrange(first, last))
    {
        sibling_cycles += sample.cycles;
    }

    auto share = static_cast<double>(sibling_cycles) / static_cast<double>(side.totals.cycles);
    return (share >= kBusyShare) ? SiblingActivity::kBusy : SiblingActivity::kIdle;
}

/**
 *  Migrations grouped per thread, each thread's migrations in time order.
 */
using MigrationsByThread = std::unordered_map<std::uint32_t, std::vector<TimedMigration>>;

/**
 *  Groups time-ordered migration impacts by thread.
 */
auto groupMigrationsByThread(const std::vector<MigrationImpact>& impacts) -> MigrationsByThread
{
    MigrationsByThread by_thread;
    for (const auto& impact : impacts)
    {
        by_thread[impact.event.tid].push_back(
            TimedMigration{.timestamp_ns = impact.event.timestamp_ns, .type = impact.type});
    }
    return by_thread;
}

/**
 *  Returns the migrations of one thread, or an empty span if it has none.
 */
auto migrationsOf(const MigrationsByThread& by_thread, std::uint32_t tid)
    -> std::span<const TimedMigration>
{
    auto it = by_thread.find(tid);
    if (it == by_thread.end())
    {
        return {};
    }
    return it->second;
}

/**
 *  A half-open time range.
 */
struct TimeRange
{
    std::uint64_t start_ns;
    std::uint64_t end_ns;
};

/**
 *  Returns the time range from the first to the last recorded event, inclusive.
 */
auto recordedRange(std::span<const core::MigrationEvent> migrations,
                   std::span<const core::PmuSample> samples) -> std::optional<TimeRange>
{
    if (migrations.empty() && samples.empty())
    {
        return std::nullopt;
    }

    auto first = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t last = 0;
    if (!migrations.empty())
    {
        first = std::min(first, migrations.front().timestamp_ns);
        last = std::max(last, migrations.back().timestamp_ns);
    }
    if (!samples.empty())
    {
        first = std::min(first, samples.front().timestamp_ns);
        last = std::max(last, samples.back().timestamp_ns);
    }
    return TimeRange{.start_ns = first, .end_ns = last + 1};
}

/**
 *  Builds a timeline for every thread with migrations or samples, ordered by thread ID.
 */
auto buildTimelines(const MigrationsByThread& migrations, const SamplesByThread& samples,
                    std::optional<TimeRange> range, std::uint64_t window_ns)
    -> std::vector<ThreadTimeline>
{
    if (!range)
    {
        return {};
    }

    std::set<std::uint32_t> tids;
    for (auto tid : std::views::keys(migrations))
    {
        tids.insert(tid);
    }
    for (auto tid : std::views::keys(samples))
    {
        tids.insert(tid);
    }

    std::vector<ThreadTimeline> timelines;
    timelines.reserve(tids.size());
    for (auto tid : tids)
    {
        timelines.push_back(ThreadTimeline{
            .tid = tid,
            .windows = buildThreadWindows(samplesOf(samples, tid), migrationsOf(migrations, tid),
                                          range->start_ns, range->end_ns, window_ns),
        });
    }
    return timelines;
}

/**
 *  Counts the impacts that meet the confidence threshold.
 */
auto countCorrelated(const std::vector<MigrationImpact>& impacts, double min_confidence)
    -> std::uint32_t
{
    std::uint32_t correlated = 0;
    for (const auto& impact : impacts)
    {
        if (impact.confidence >= min_confidence)
        {
            ++correlated;
        }
    }
    return correlated;
}

/**
 *  Running totals for one thread while aggregating impacts.
 */
struct ThreadAccumulator
{
    std::uint32_t pid = 0;
    std::string comm;
    std::uint32_t total = 0;
    std::uint32_t p_to_e = 0;
    std::uint32_t e_to_p = 0;
    std::uint32_t p_to_p = 0;
    std::uint32_t e_to_e = 0;

    // Only accumulate from impacts meeting confidence threshold
    double p_to_e_ipc_sum = 0.0;
    std::uint32_t p_to_e_confident = 0;
    double e_to_p_ipc_sum = 0.0;
    std::uint32_t e_to_p_confident = 0;
    double cache_miss_sum = 0.0;
    std::uint32_t cross_type_confident = 0;
};

/**
 *  Counts one migration in the thread's per-type tallies.
 */
void countMigrationType(ThreadAccumulator& acc, core::MigrationType type) noexcept
{
    switch (type)
    {
        case core::MigrationType::kPToE:
            ++acc.p_to_e;
            break;
        case core::MigrationType::kEToP:
            ++acc.e_to_p;
            break;
        case core::MigrationType::kPToP:
            ++acc.p_to_p;
            break;
        case core::MigrationType::kEToE:
            ++acc.e_to_e;
            break;
        case core::MigrationType::kUnknown:
            break;
    }
}

/**
 *  Adds the performance deltas of a cross-type migration; other types are ignored.
 */
void addCrossTypeDeltas(ThreadAccumulator& acc, const MigrationImpact& impact) noexcept
{
    if (impact.type == core::MigrationType::kPToE)
    {
        acc.p_to_e_ipc_sum += impact.ipc_delta;
        ++acc.p_to_e_confident;
    }
    else if (impact.type == core::MigrationType::kEToP)
    {
        acc.e_to_p_ipc_sum += impact.ipc_delta;
        ++acc.e_to_p_confident;
    }
    else
    {
        return;
    }

    acc.cache_miss_sum += impact.cache_miss_delta;
    ++acc.cross_type_confident;
}

/**
 *  Adds one migration impact to its thread's accumulator.
 *
 *  @param      acc             The accumulator of the impact's thread.
 *  @param      impact          The migration impact to add.
 *  @param      min_confidence  Minimum confidence for the deltas to be included.
 */
void addImpact(ThreadAccumulator& acc, const MigrationImpact& impact, double min_confidence)
{
    if (acc.total == 0)
    {
        acc.pid = impact.event.pid;
        acc.comm = std::string(impact.event.commAsStringView());
    }

    ++acc.total;
    countMigrationType(acc, impact.type);

    // Every migration is counted, but deltas only from confident measurements
    if (impact.confidence < min_confidence)
    {
        return;
    }
    addCrossTypeDeltas(acc, impact);
}

/**
 *  Averages a sum over a count, or returns 0.0 when there is nothing to average.
 */
constexpr auto average(double sum, std::uint32_t count) noexcept -> double
{
    return count > 0 ? sum / static_cast<double>(count) : 0.0;
}

/**
 *  Builds the final statistics of one thread from its accumulator.
 *
 *  @param      tid  The thread ID.
 *  @param      acc  The thread's accumulated totals.
 *  @return     The thread's statistics.
 */
auto toThreadStatistics(std::uint32_t tid, const ThreadAccumulator& acc) -> ThreadStatistics
{
    return ThreadStatistics{
        .tid = tid,
        .pid = acc.pid,
        .comm = acc.comm,
        .total_migrations = acc.total,
        .p_to_e_migrations = acc.p_to_e,
        .e_to_p_migrations = acc.e_to_p,
        .p_to_p_migrations = acc.p_to_p,
        .e_to_e_migrations = acc.e_to_e,
        .avg_ipc_loss_on_p_to_e = average(acc.p_to_e_ipc_sum, acc.p_to_e_confident),
        .avg_ipc_gain_on_e_to_p = average(acc.e_to_p_ipc_sum, acc.e_to_p_confident),
        .avg_cache_miss_delta = average(acc.cache_miss_sum, acc.cross_type_confident),
        .measured_p_to_e_migrations = acc.p_to_e_confident,
        .measured_e_to_p_migrations = acc.e_to_p_confident,
    };
}

}  // namespace

MigrationAnalyzer::MigrationAnalyzer(const EventStore& store,
                                     const core::TopologyMap& topology) noexcept
    : store_(&store), topology_(&topology)
{
}

void MigrationAnalyzer::setMaxSampleGap(std::uint64_t gap_ns) noexcept
{
    max_sample_gap_ns_ = gap_ns;
}

void MigrationAnalyzer::setMinConfidence(double threshold) noexcept
{
    min_confidence_ = threshold;
}

void MigrationAnalyzer::setWindowSize(std::uint64_t window_ns) noexcept
{
    window_ns_ = window_ns;
}

void MigrationAnalyzer::setMeasurementSpan(std::uint64_t span_ns) noexcept
{
    measurement_span_ns_ = span_ns;
}

auto MigrationAnalyzer::analyze() const -> AnalysisResult
{
    auto migrations = store_->allMigrations();
    auto samples_by_thread = groupSamplesByThread(store_->allPmuSamples());
    auto migration_times = groupMigrationTimesByThread(migrations);
    auto samples_by_cpu = groupSamplesByCpu(store_->allCpuSamples());

    // Compute per-migration performance impact
    std::vector<MigrationImpact> impacts;
    impacts.reserve(migrations.size());
    for (const auto& migration : migrations)
    {
        impacts.push_back(
            computeImpact(migration, samplesOf(samples_by_thread, migration.tid),
                          migrationTimesOf(migration_times, migration.tid),
                          pCoreSiblingSamples(migration, *topology_, samples_by_cpu)));
    }

    // Aggregate into per-type and per-thread statistics and timelines
    auto correlated = countCorrelated(impacts, min_confidence_);
    auto type_stats = aggregateByType(impacts);
    auto sibling_stats = aggregateBySibling(impacts, min_confidence_);
    auto thread_stats = aggregateByThread(impacts);
    auto timelines = buildTimelines(groupMigrationsByThread(impacts), samples_by_thread,
                                    recordedRange(migrations, store_->allPmuSamples()), window_ns_);

    return AnalysisResult{
        .impacts = std::move(impacts),
        .type_stats = std::move(type_stats),
        .sibling_stats = std::move(sibling_stats),
        .thread_stats = std::move(thread_stats),
        .total_migrations = static_cast<std::uint32_t>(migrations.size()),
        .correlated_migrations = correlated,
        .thread_timelines = std::move(timelines),
    };
}

auto MigrationAnalyzer::computeImpact(
    const core::MigrationEvent& migration, std::span<const core::PmuSample> thread_samples,
    std::span<const std::uint64_t> thread_migration_times,
    std::optional<std::span<const core::CpuSample>> sibling_samples) const -> MigrationImpact
{
    // Classify migration type using topology
    auto type = core::classifyMigration(migration, *topology_);

    // The interval containing the migration mixes both cores, so it is skipped
    auto limits =
        measurementLimits(thread_migration_times, migration.timestamp_ns, measurement_span_ns_);
    auto before = measureBefore(thread_samples, migration.timestamp_ns, limits);
    auto after = measureAfter(thread_samples, migration.timestamp_ns, limits);

    // If either interval is missing, return a zero-confidence impact
    if (!before || !after)
    {
        return makeUncorrelatedImpact(migration, type);
    }

    // Compute time gaps between the measured intervals and the migration
    auto gap_before_ns = migration.timestamp_ns - before->end_ns;
    auto gap_after_ns = after->start_ns - migration.timestamp_ns;

    // Reject samples that are too far from the migration event
    if (gap_before_ns > max_sample_gap_ns_ || gap_after_ns > max_sample_gap_ns_)
    {
        return makeUncorrelatedImpact(migration, type);
    }

    // Compute performance deltas across the migration boundary
    double ipc_delta = after->totals.ipc() - before->totals.ipc();
    std::optional<double> speed_change;
    double speed_before = before->totals.instructionsPerSecond();
    double speed_after = after->totals.instructionsPerSecond();
    if (speed_before > 0.0 && speed_after > 0.0)
    {
        speed_change = (speed_after / speed_before) - 1.0;
    }
    double cache_miss_delta = after->totals.llcMissRate() - before->totals.llcMissRate();
    double branch_miss_delta = after->totals.branchMissRate() - before->totals.branchMissRate();

    double confidence = calculateConfidence(gap_before_ns, gap_after_ns);

    auto p_core_sibling = SiblingActivity::kUnknown;
    if (sibling_samples)
    {
        const auto& p_core_side = (type == core::MigrationType::kPToE) ? *before : *after;
        p_core_sibling = siblingActivity(*sibling_samples, p_core_side);
    }

    return MigrationImpact{
        .event = migration,
        .type = type,
        .ipc_delta = ipc_delta,
        .speed_change = speed_change,
        .cache_miss_delta = cache_miss_delta,
        .branch_miss_delta = branch_miss_delta,
        .confidence = confidence,
        .p_core_sibling = p_core_sibling,
    };
}

auto MigrationAnalyzer::calculateConfidence(std::uint64_t gap_before_ns,
                                            std::uint64_t gap_after_ns) const noexcept -> double
{
    // Use the larger of the two gaps as the dominant uncertainty factor.
    auto max_gap = std::max(gap_before_ns, gap_after_ns);

    if (max_gap >= max_sample_gap_ns_)
    {
        return 0.0;
    }

    // Exponential decay: confidence = exp(-3 * gap / max_gap)
    constexpr double kDecayRate = 3.0;
    double normalized_gap = static_cast<double>(max_gap) / static_cast<double>(max_sample_gap_ns_);

    return std::exp(-kDecayRate * normalized_gap);
}

auto MigrationAnalyzer::aggregateByType(const std::vector<MigrationImpact>& impacts) const
    -> std::vector<MigrationTypeStats>
{
    // Accumulators for each migration type
    struct Accumulator
    {
        std::uint32_t count = 0;
        double ipc_sum = 0.0;
        SpeedChangeMean speed;
        double cache_miss_sum = 0.0;
        double branch_miss_sum = 0.0;
        double confidence_sum = 0.0;
    };

    // Use an array indexed by MigrationType value
    constexpr std::size_t kTypeCount = 5;
    std::array<Accumulator, kTypeCount> accumulators{};

    for (const auto& impact : impacts)
    {
        // Only include impacts that meet the confidence threshold
        if (impact.confidence < min_confidence_)
        {
            continue;
        }

        auto idx = static_cast<std::size_t>(impact.type);
        if (idx >= kTypeCount)
        {
            continue;
        }

        auto& acc = accumulators.at(idx);
        ++acc.count;
        acc.ipc_sum += impact.ipc_delta;
        acc.speed.add(impact.speed_change);
        acc.cache_miss_sum += impact.cache_miss_delta;
        acc.branch_miss_sum += impact.branch_miss_delta;
        acc.confidence_sum += impact.confidence;
    }

    // Convert accumulators to MigrationTypeStats, skipping types with zero count
    std::vector<MigrationTypeStats> result;

    for (std::size_t i = 0; i < kTypeCount; ++i)
    {
        const auto& acc = accumulators.at(i);
        if (acc.count == 0)
        {
            continue;
        }

        auto divisor = static_cast<double>(acc.count);
        result.push_back(MigrationTypeStats{
            .type = static_cast<core::MigrationType>(i),
            .count = acc.count,
            .avg_ipc_delta = acc.ipc_sum / divisor,
            .avg_speed_change = acc.speed.value(),
            .avg_cache_miss_delta = acc.cache_miss_sum / divisor,
            .avg_branch_miss_delta = acc.branch_miss_sum / divisor,
            .avg_confidence = acc.confidence_sum / divisor,
        });
    }

    return result;
}

auto MigrationAnalyzer::aggregateByThread(const std::vector<MigrationImpact>& impacts) const
    -> std::vector<ThreadStatistics>
{
    std::unordered_map<std::uint32_t, ThreadAccumulator> thread_map;

    for (const auto& impact : impacts)
    {
        addImpact(thread_map[impact.event.tid], impact, min_confidence_);
    }

    std::vector<ThreadStatistics> result;
    result.reserve(thread_map.size());

    for (const auto& [tid, acc] : thread_map)
    {
        result.push_back(toThreadStatistics(tid, acc));
    }

    // Most migrations first, ties by tid so the order does not depend on hash map iteration
    std::ranges::sort(result,
                      [](const ThreadStatistics& lhs, const ThreadStatistics& rhs)
                      {
                          if (lhs.total_migrations != rhs.total_migrations)
                          {
                              return lhs.total_migrations > rhs.total_migrations;
                          }
                          return lhs.tid < rhs.tid;
                      });

    return result;
}

}  // namespace threveal::analysis
