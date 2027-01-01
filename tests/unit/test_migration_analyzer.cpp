/**
 *  @file       test_migration_analyzer.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for MigrationAnalyzer.
 */

#include "threveal/analysis/event_store.hpp"
#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <vector>

using Catch::Approx;
using threveal::analysis::EventStore;
using threveal::analysis::MigrationAnalyzer;
using threveal::analysis::SiblingActivity;
using threveal::core::CpuId;
using threveal::core::CpuSample;
using threveal::core::MigrationEvent;
using threveal::core::MigrationType;
using threveal::core::PmuSample;
using threveal::core::TopologyMap;

namespace
{

auto makeTestTopology() -> TopologyMap
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3, 4, 5};
    std::vector<CpuId> e_cores = {12, 13, 14, 15, 16, 17};
    return TopologyMap{p_cores, e_cores};
}

/**
 *  Two P-cores with two hyper-threads each (CPUs 0 and 1, 2 and 3) and two E-cores (4 and 5).
 */
auto makeSmtTopology() -> TopologyMap
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3};
    std::vector<CpuId> e_cores = {4, 5};
    std::vector<CpuId> core_ids = {0, 0, 4, 4, 8, 9};
    return TopologyMap{p_cores, e_cores, core_ids};
}

auto makeMigration(std::uint64_t timestamp_ns, std::uint32_t tid, CpuId src, CpuId dst)
    -> MigrationEvent
{
    MigrationEvent event{
        .timestamp_ns = timestamp_ns,
        .pid = tid,
        .tid = tid,
        .src_cpu = src,
        .dst_cpu = dst,
        .comm = {},
    };

    auto name = "thread_" + std::to_string(tid);
    std::copy_n(name.begin(), std::min(name.size(), event.comm.size() - 1), event.comm.begin());
    return event;
}

auto makePmuSample(std::uint64_t timestamp_ns, std::uint32_t tid, CpuId cpu,
                   std::uint64_t instructions, std::uint64_t cycles, std::uint64_t llc_misses,
                   std::uint64_t llc_references, std::uint64_t branch_misses) -> PmuSample
{
    return PmuSample{
        .timestamp_ns = timestamp_ns,
        .tid = tid,
        .cpu_id = cpu,
        .instructions = instructions,
        .cycles = cycles,
        .llc_misses = llc_misses,
        .llc_references = llc_references,
        .branch_misses = branch_misses,
        .running_ns = 0,
    };
}

auto makeHighPerfSample(std::uint64_t timestamp_ns, std::uint32_t tid, CpuId cpu) -> PmuSample
{
    return makePmuSample(timestamp_ns, tid, cpu, 2'000'000, 1'000'000, 100, 1000, 50);
}

auto makeLowPerfSample(std::uint64_t timestamp_ns, std::uint32_t tid, CpuId cpu) -> PmuSample
{
    return makePmuSample(timestamp_ns, tid, cpu, 1'000'000, 1'000'000, 200, 1000, 100);
}

/**
 *  Adds a CPU sample with the given busy time every millisecond from one time to another.
 */
void addCpuSamples(EventStore& store, CpuId cpu, std::uint64_t from_ms, std::uint64_t to_ms,
                   std::uint64_t busy_ns)
{
    for (auto ms = from_ms; ms <= to_ms; ++ms)
    {
        store.addCpuSample(
            CpuSample{.timestamp_ns = ms * 1'000'000, .cpu_id = cpu, .busy_ns = busy_ns});
    }
}

/**
 *  Adds the first sample after a migration and the complete interval that follows it.
 */
void addSamplesAfterMigration(EventStore& store, const PmuSample& first)
{
    constexpr std::uint64_t kFollowingIntervalNs = 50'000;

    store.addPmuSample(first);

    auto following = first;
    following.timestamp_ns += kFollowingIntervalNs;
    store.addPmuSample(following);
}

}  // namespace

TEST_CASE("MigrationAnalyzer with empty store", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();
    MigrationAnalyzer analyzer(store, topology);

    auto result = analyzer.analyze();

    REQUIRE(result.total_migrations == 0);
    REQUIRE(result.correlated_migrations == 0);
    REQUIRE(result.impacts.empty());
    REQUIRE(result.type_stats.empty());
    REQUIRE(result.thread_stats.empty());
}

TEST_CASE("MigrationAnalyzer with migrations but no PMU samples", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addMigration(makeMigration(5'000'000, 42, 0, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.total_migrations == 1);
    REQUIRE(result.correlated_migrations == 0);
    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].type == MigrationType::kPToE);
    REQUIRE(result.impacts[0].confidence == 0.0);
    REQUIRE(result.impacts[0].ipc_delta == 0.0);
    REQUIRE(result.impacts[0].cache_miss_delta == 0.0);
}

TEST_CASE("MigrationAnalyzer computes IPC delta correctly", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(6'000'000, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    const auto& impact = result.impacts[0];

    REQUIRE(impact.type == MigrationType::kPToE);
    REQUIRE(impact.ipc_delta == Approx(-1.0));
    REQUIRE(impact.cache_miss_delta == Approx(0.1));
    REQUIRE(impact.branch_miss_delta == Approx(0.0001 - 0.000025));
    REQUIRE(impact.confidence > 0.0);
    REQUIRE(impact.confidence <= 1.0);
}

TEST_CASE("MigrationAnalyzer computes positive IPC delta for E-to-P",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeLowPerfSample(4'000'000, 42, 12));
    store.addMigration(makeMigration(5'000'000, 42, 12, 0));
    addSamplesAfterMigration(store, makeHighPerfSample(6'000'000, 42, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    const auto& impact = result.impacts[0];

    REQUIRE(impact.type == MigrationType::kEToP);
    REQUIRE(impact.ipc_delta == Approx(1.0));
    REQUIRE(impact.cache_miss_delta == Approx(-0.1));
}

TEST_CASE("MigrationAnalyzer confidence is high for close samples", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    // 100ns gap on each side
    store.addPmuSample(makeHighPerfSample(4'999'900, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(5'000'100, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].confidence > 0.99);
}

TEST_CASE("MigrationAnalyzer confidence decays with distance", "[analysis][MigrationAnalyzer]")
{
    auto topology = makeTestTopology();

    constexpr std::uint64_t kBase = 50'000'000;

    auto compute_confidence = [&](std::uint64_t gap_ns) -> double
    {
        EventStore store;
        store.addPmuSample(makeHighPerfSample(kBase - gap_ns, 42, 0));
        store.addMigration(makeMigration(kBase, 42, 0, 12));
        addSamplesAfterMigration(store, makeLowPerfSample(kBase + gap_ns, 42, 12));

        MigrationAnalyzer analyzer(store, topology);
        auto result = analyzer.analyze();
        return result.impacts[0].confidence;
    };

    double conf_close = compute_confidence(100'000);
    double conf_medium = compute_confidence(3'000'000);
    double conf_far = compute_confidence(8'000'000);

    REQUIRE(conf_close > conf_medium);
    REQUIRE(conf_medium > conf_far);
    REQUIRE(conf_far > 0.0);
    REQUIRE(conf_close == Approx(std::exp(-3.0 * 0.1 / 10.0)).epsilon(0.001));
}

TEST_CASE("MigrationAnalyzer confidence is zero beyond max gap", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(0, 42, 0));
    store.addMigration(makeMigration(15'000'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(16'000'000, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].confidence == 0.0);
    REQUIRE(result.impacts[0].ipc_delta == 0.0);
}

TEST_CASE("MigrationAnalyzer respects custom max sample gap", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(0, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(10'000'000, 42, 12));

    SECTION("within default 10ms gap")
    {
        MigrationAnalyzer analyzer(store, topology);
        auto result = analyzer.analyze();
        REQUIRE(result.impacts[0].confidence > 0.0);
    }

    SECTION("exceeds custom 2ms gap")
    {
        MigrationAnalyzer analyzer(store, topology);
        analyzer.setMaxSampleGap(2'000'000);
        auto result = analyzer.analyze();
        REQUIRE(result.impacts[0].confidence == 0.0);
    }
}

TEST_CASE("MigrationAnalyzer handles only pre-migration sample", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].confidence == 0.0);
    REQUIRE(result.impacts[0].ipc_delta == 0.0);
}

TEST_CASE("MigrationAnalyzer handles only post-migration sample", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(6'000'000, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].confidence == 0.0);
    REQUIRE(result.impacts[0].ipc_delta == 0.0);
}

TEST_CASE("MigrationAnalyzer handles samples from wrong thread", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(4'000'000, 99, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(6'000'000, 99, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].confidence == 0.0);
}

TEST_CASE("MigrationAnalyzer handles zero-cycle PMU samples", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makePmuSample(4'000'000, 42, 0, 0, 0, 0, 0, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makePmuSample(6'000'000, 42, 12, 0, 0, 0, 0, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].ipc_delta == 0.0);
    REQUIRE(result.impacts[0].cache_miss_delta == 0.0);
    REQUIRE(result.impacts[0].branch_miss_delta == 0.0);
    REQUIRE(result.impacts[0].confidence > 0.0);
}

TEST_CASE("MigrationAnalyzer min confidence controls aggregation", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(0, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(10'000'000, 42, 12));

    SECTION("default threshold includes moderate confidence")
    {
        MigrationAnalyzer analyzer(store, topology);
        auto result = analyzer.analyze();
        REQUIRE(result.correlated_migrations == 1);
        REQUIRE_FALSE(result.type_stats.empty());
    }

    SECTION("high threshold excludes moderate confidence")
    {
        MigrationAnalyzer analyzer(store, topology);
        analyzer.setMinConfidence(0.95);
        auto result = analyzer.analyze();

        REQUIRE(result.total_migrations == 1);
        REQUIRE(result.correlated_migrations == 0);
        REQUIRE(result.type_stats.empty());
    }
}

TEST_CASE("MigrationAnalyzer correlates multiple migrations with interleaved samples",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addMigration(makeMigration(2'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(3'000'000, 42, 12));
    store.addMigration(makeMigration(4'000'000, 42, 12, 0));
    addSamplesAfterMigration(store, makeHighPerfSample(5'000'000, 42, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 2);

    REQUIRE(result.impacts[0].type == MigrationType::kPToE);
    REQUIRE(result.impacts[0].ipc_delta == Approx(-1.0));

    REQUIRE(result.impacts[1].type == MigrationType::kEToP);
    REQUIRE(result.impacts[1].ipc_delta == Approx(1.0));
}

TEST_CASE("MigrationAnalyzer aggregates by type", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(900'000, 42, 0));
    store.addMigration(makeMigration(1'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(1'100'000, 42, 12));

    store.addPmuSample(makeLowPerfSample(1'900'000, 43, 12));
    store.addMigration(makeMigration(2'000'000, 43, 12, 0));
    addSamplesAfterMigration(store, makeHighPerfSample(2'100'000, 43, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.type_stats.size() == 2);

    auto p_to_e = std::ranges::find_if(result.type_stats,
                                       [](const auto& stats)
                                       {
                                           return stats.type == MigrationType::kPToE;
                                       });

    REQUIRE(p_to_e != result.type_stats.end());
    REQUIRE(p_to_e->count == 1);
}

TEST_CASE("MigrationAnalyzer aggregates by thread", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(900'000, 42, 0));
    store.addMigration(makeMigration(1'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(1'100'000, 42, 12));

    store.addPmuSample(makeHighPerfSample(1'900'000, 42, 0));
    store.addMigration(makeMigration(2'000'000, 42, 0, 13));
    addSamplesAfterMigration(store, makeLowPerfSample(2'100'000, 42, 13));

    store.addPmuSample(makeLowPerfSample(2'900'000, 43, 12));
    store.addMigration(makeMigration(3'000'000, 43, 12, 0));
    addSamplesAfterMigration(store, makeHighPerfSample(3'100'000, 43, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 2);

    REQUIRE(result.thread_stats[0].tid == 42);
    REQUIRE(result.thread_stats[0].total_migrations == 2);
    REQUIRE(result.thread_stats[0].p_to_e_migrations == 2);
    REQUIRE(result.thread_stats[0].e_to_p_migrations == 0);
    REQUIRE(result.thread_stats[0].avg_ipc_loss_on_p_to_e == Approx(-1.0));
    REQUIRE(result.thread_stats[0].avg_ipc_gain_on_e_to_p == 0.0);

    REQUIRE(result.thread_stats[1].tid == 43);
    REQUIRE(result.thread_stats[1].total_migrations == 1);
    REQUIRE(result.thread_stats[1].p_to_e_migrations == 0);
    REQUIRE(result.thread_stats[1].e_to_p_migrations == 1);
    REQUIRE(result.thread_stats[1].avg_ipc_gain_on_e_to_p == Approx(1.0));
}

TEST_CASE("MigrationAnalyzer thread stats count all migration types",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(900'000, 42, 0));
    store.addMigration(makeMigration(1'000'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(1'100'000, 42, 12));

    store.addPmuSample(makeLowPerfSample(1'900'000, 42, 12));
    store.addMigration(makeMigration(2'000'000, 42, 12, 0));
    store.addPmuSample(makeHighPerfSample(2'100'000, 42, 0));

    store.addPmuSample(makeHighPerfSample(2'900'000, 42, 0));
    store.addMigration(makeMigration(3'000'000, 42, 0, 1));
    store.addPmuSample(makeHighPerfSample(3'100'000, 42, 1));

    store.addPmuSample(makeLowPerfSample(3'900'000, 42, 12));
    store.addMigration(makeMigration(4'000'000, 42, 12, 13));
    store.addPmuSample(makeLowPerfSample(4'100'000, 42, 13));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 1);
    const auto& stats = result.thread_stats[0];

    REQUIRE(stats.total_migrations == 4);
    REQUIRE(stats.p_to_e_migrations == 1);
    REQUIRE(stats.e_to_p_migrations == 1);
    REQUIRE(stats.p_to_p_migrations == 1);
    REQUIRE(stats.e_to_e_migrations == 1);
}

TEST_CASE("MigrationAnalyzer result counts are consistent", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    for (int i = 0; i < 5; ++i)
    {
        auto ts = static_cast<std::uint64_t>(i + 1) * 2'000'000;
        store.addPmuSample(makeHighPerfSample(ts - 100'000, 42, 0));
        store.addMigration(makeMigration(ts, 42, 0, 12));
        store.addPmuSample(makeLowPerfSample(ts + 100'000, 42, 12));
    }

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == result.total_migrations);

    std::uint32_t type_sum = 0;
    for (const auto& stats : result.type_stats)
    {
        type_sum += stats.count;
    }

    REQUIRE(type_sum == result.correlated_migrations);

    std::uint32_t thread_sum = 0;
    for (const auto& stats : result.thread_stats)
    {
        thread_sum += stats.total_migrations;
    }

    REQUIRE(thread_sum == result.total_migrations);
}

TEST_CASE("MigrationAnalyzer orders threads with equal migration counts by tid",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    for (std::uint32_t tid : {41U, 42U, 43U})
    {
        store.addMigration(makeMigration(tid * 1'000'000ULL, tid, 0, 12));
    }

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 3);
    REQUIRE(result.thread_stats[0].tid == 41);
    REQUIRE(result.thread_stats[1].tid == 42);
    REQUIRE(result.thread_stats[2].tid == 43);
}

TEST_CASE("MigrationAnalyzer thread stats carry pid and comm", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addMigration(makeMigration(1'000'000, 42, 0, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 1);
    REQUIRE(result.thread_stats[0].pid == 42);
    REQUIRE(result.thread_stats[0].comm == "thread_42");
}

TEST_CASE("MigrationAnalyzer thread averages exclude low-confidence impacts",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(900'000, 42, 0));
    store.addMigration(makeMigration(1'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(1'100'000, 42, 12));

    // No samples within the max gap, so this impact has zero confidence
    store.addMigration(makeMigration(50'000'000, 42, 0, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 1);
    const auto& stats = result.thread_stats[0];

    REQUIRE(stats.p_to_e_migrations == 2);
    REQUIRE(stats.measured_p_to_e_migrations == 1);
    REQUIRE(stats.avg_ipc_loss_on_p_to_e == Approx(-1.0));
    REQUIRE(stats.avg_cache_miss_delta == Approx(0.1));
}

TEST_CASE("MigrationAnalyzer thread cache delta averages over all cross-type migrations",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(900'000, 42, 0));
    store.addMigration(makeMigration(1'000'000, 42, 0, 12));
    addSamplesAfterMigration(store, makeLowPerfSample(1'100'000, 42, 12));

    store.addPmuSample(makeHighPerfSample(1'900'000, 42, 0));
    store.addMigration(makeMigration(2'000'000, 42, 0, 13));
    addSamplesAfterMigration(store, makeLowPerfSample(2'100'000, 42, 13));

    store.addPmuSample(makeLowPerfSample(2'900'000, 42, 12));
    store.addMigration(makeMigration(3'000'000, 42, 12, 0));
    addSamplesAfterMigration(store, makeHighPerfSample(3'100'000, 42, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.thread_stats.size() == 1);
    const auto& stats = result.thread_stats[0];

    // Two P to E migrations at +0.1 and one E to P migration at -0.1
    REQUIRE(stats.avg_cache_miss_delta == Approx(0.1 / 3.0));
    REQUIRE(stats.avg_ipc_loss_on_p_to_e == Approx(-1.0));
    REQUIRE(stats.avg_ipc_gain_on_e_to_p == Approx(1.0));
    REQUIRE(stats.measured_p_to_e_migrations == 2);
    REQUIRE(stats.measured_e_to_p_migrations == 1);
}

TEST_CASE("MigrationAnalyzer skips the interval that contains the migration",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    store.addPmuSample(makePmuSample(6'000'000, 42, 12, 1'500'000, 1'000'000, 150, 1000, 75));
    store.addPmuSample(makeLowPerfSample(7'000'000, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    const auto& impact = result.impacts[0];

    REQUIRE(impact.ipc_delta == Approx(-1.0));
    REQUIRE(impact.cache_miss_delta == Approx(0.1));
    REQUIRE(impact.branch_miss_delta == Approx(0.0001 - 0.000025));
}

TEST_CASE("MigrationAnalyzer treats a sample at the migration as the end of the interval before",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 0));
    store.addMigration(makeMigration(5'000'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(6'000'000, 42, 12));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    const auto& impact = result.impacts[0];

    REQUIRE(impact.ipc_delta == Approx(-1.0));
    REQUIRE(impact.confidence == Approx(1.0));
}

TEST_CASE("MigrationAnalyzer combines the intervals on each side of a migration",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makePmuSample(2'000'000, 42, 0, 1'000'000, 3'000'000, 300, 1000, 10));
    store.addPmuSample(makeHighPerfSample(3'000'000, 42, 0));
    store.addMigration(makeMigration(3'500'000, 42, 0, 12));
    store.addPmuSample(makePmuSample(4'000'000, 42, 12, 10'000'000, 1'000'000, 0, 1000, 0));
    store.addPmuSample(makeLowPerfSample(5'000'000, 42, 12));
    store.addPmuSample(makePmuSample(6'000'000, 42, 12, 3'000'000, 1'000'000, 0, 1000, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    const auto& impact = result.impacts[0];

    REQUIRE(impact.ipc_delta == Approx(2.0 - 0.75));
    REQUIRE(impact.cache_miss_delta == Approx(0.1 - 0.2));
    REQUIRE(impact.branch_miss_delta == Approx((100.0 / 4'000'000) - (60.0 / 3'000'000)));
}

TEST_CASE("MigrationAnalyzer measures only up to the neighbouring migrations",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 0));
    store.addMigration(makeMigration(2'200'000, 42, 0, 1));
    store.addMigration(makeMigration(2'400'000, 42, 1, 0));
    store.addPmuSample(makePmuSample(3'000'000, 42, 0, 1'000'000, 4'000'000, 0, 1000, 0));
    store.addPmuSample(makeHighPerfSample(3'500'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));

    store.addMigration(makeMigration(4'500'000, 42, 0, 12));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 12));
    store.addPmuSample(makeLowPerfSample(5'500'000, 42, 12));
    store.addPmuSample(makeLowPerfSample(6'000'000, 42, 12));

    store.addMigration(makeMigration(6'500'000, 42, 12, 13));
    store.addMigration(makeMigration(6'800'000, 42, 13, 12));
    store.addPmuSample(makePmuSample(7'000'000, 42, 12, 1'000'000, 4'000'000, 0, 1000, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 5);
    const auto& impact = result.impacts[2];

    REQUIRE(impact.event.timestamp_ns == 4'500'000);
    REQUIRE(impact.ipc_delta == Approx(-1.0));
}

TEST_CASE("MigrationAnalyzer measures only while the thread stays on one CPU",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 1));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 1));
    store.addPmuSample(makePmuSample(3'000'000, 42, 0, 1'000'000, 4'000'000, 0, 1000, 0));
    store.addPmuSample(makeHighPerfSample(3'500'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));

    store.addMigration(makeMigration(4'500'000, 42, 0, 12));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 12));
    store.addPmuSample(makeLowPerfSample(5'500'000, 42, 12));
    store.addPmuSample(makeLowPerfSample(6'000'000, 42, 12));
    store.addPmuSample(makePmuSample(7'000'000, 42, 13, 1'000'000, 4'000'000, 0, 1000, 0));

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.impacts.size() == 1);
    REQUIRE(result.impacts[0].ipc_delta == Approx(-1.0));
}

TEST_CASE("MigrationAnalyzer uses the configured measurement span", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makePmuSample(2'000'000, 42, 0, 1'000'000, 3'000'000, 0, 1000, 0));
    store.addPmuSample(makePmuSample(3'000'000, 42, 0, 1'000'000, 1'000'000, 0, 1000, 0));
    store.addPmuSample(makePmuSample(4'000'000, 42, 0, 2'000'000, 1'000'000, 0, 1000, 0));
    store.addMigration(makeMigration(4'500'000, 42, 0, 12));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 12));
    store.addPmuSample(makePmuSample(6'000'000, 42, 12, 1'000'000, 1'000'000, 0, 1000, 0));
    store.addPmuSample(makePmuSample(7'000'000, 42, 12, 3'000'000, 1'000'000, 0, 1000, 0));
    store.addPmuSample(makePmuSample(8'000'000, 42, 12, 1'000'000, 3'000'000, 0, 1000, 0));

    MigrationAnalyzer analyzer(store, topology);

    SECTION("two intervals on each side")
    {
        analyzer.setMeasurementSpan(2'000'000);
        auto result = analyzer.analyze();

        REQUIRE(result.impacts[0].ipc_delta == Approx(2.0 - 1.5));
    }

    SECTION("only the nearest interval")
    {
        analyzer.setMeasurementSpan(0);
        auto result = analyzer.analyze();

        REQUIRE(result.impacts[0].ipc_delta == Approx(1.0 - 2.0));
    }
}

TEST_CASE("MigrationAnalyzer tells whether the P-core sibling was busy after an E to P migration",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeSmtTopology();

    // Thread 42 moves from E-core 4 to CPU 0, measured on CPU 0 from 4 to 6 ms
    store.addPmuSample(makeLowPerfSample(1'000'000, 42, 4));
    store.addPmuSample(makeLowPerfSample(2'000'000, 42, 4));
    store.addPmuSample(makeLowPerfSample(3'000'000, 42, 4));
    store.addMigration(makeMigration(3'500'000, 42, 4, 0));
    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(6'000'000, 42, 0));

    auto sibling = [&]
    {
        MigrationAnalyzer analyzer(store, topology);
        return analyzer.analyze().impacts[0].p_core_sibling;
    };

    SECTION("the sibling runs as long as the thread")
    {
        addCpuSamples(store, 1, 3, 7, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kBusy);
    }

    SECTION("the sibling runs half as long as the thread")
    {
        addCpuSamples(store, 1, 3, 7, 500'000);
        REQUIRE(sibling() == SiblingActivity::kBusy);
    }

    SECTION("the sibling runs less than half as long as the thread")
    {
        addCpuSamples(store, 1, 3, 7, 400'000);
        REQUIRE(sibling() == SiblingActivity::kIdle);
    }

    SECTION("the sibling runs only outside the measured time")
    {
        addCpuSamples(store, 1, 3, 4, 1'000'000);
        addCpuSamples(store, 1, 5, 6, 1'000);
        addCpuSamples(store, 1, 7, 7, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kIdle);
    }

    SECTION("a different P-core is busy")
    {
        addCpuSamples(store, 1, 3, 7, 1'000);
        addCpuSamples(store, 2, 3, 7, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kIdle);
    }

    SECTION("the sibling has no samples")
    {
        addCpuSamples(store, 2, 3, 7, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kUnknown);
    }
}

TEST_CASE("MigrationAnalyzer compares the sibling's busy time with the measured time",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeSmtTopology();

    auto fast = [](std::uint64_t timestamp_ns, CpuId cpu)
    {
        return makePmuSample(timestamp_ns, 42, cpu, 8'000'000, 4'000'000, 0, 1000, 0);
    };

    store.addPmuSample(makeLowPerfSample(1'000'000, 42, 4));
    store.addPmuSample(makeLowPerfSample(2'000'000, 42, 4));
    store.addMigration(makeMigration(2'500'000, 42, 4, 0));
    store.addPmuSample(fast(3'000'000, 0));
    store.addPmuSample(fast(4'000'000, 0));
    store.addPmuSample(fast(5'000'000, 0));
    addCpuSamples(store, 1, 3, 5, 1'000'000);

    MigrationAnalyzer analyzer(store, topology);
    REQUIRE(analyzer.analyze().impacts[0].p_core_sibling == SiblingActivity::kBusy);
}

TEST_CASE("MigrationAnalyzer checks the P-core sibling before a P to E migration",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeSmtTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 3));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 3));
    store.addPmuSample(makeHighPerfSample(3'000'000, 42, 3));
    store.addMigration(makeMigration(3'500'000, 42, 3, 5));
    store.addPmuSample(makeLowPerfSample(4'000'000, 42, 5));
    store.addPmuSample(makeLowPerfSample(5'000'000, 42, 5));

    auto sibling = [&]
    {
        MigrationAnalyzer analyzer(store, topology);
        return analyzer.analyze().impacts[0].p_core_sibling;
    };

    SECTION("the sibling runs while the P-core is measured")
    {
        addCpuSamples(store, 2, 1, 5, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kBusy);
    }

    SECTION("the sibling runs only after the thread left")
    {
        addCpuSamples(store, 2, 1, 3, 1'000);
        addCpuSamples(store, 2, 4, 5, 1'000'000);
        REQUIRE(sibling() == SiblingActivity::kIdle);
    }
}

TEST_CASE("MigrationAnalyzer leaves the P-core sibling unknown when it cannot tell",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 0));
    store.addMigration(makeMigration(2'500'000, 42, 0, 2));
    store.addPmuSample(makeHighPerfSample(3'000'000, 42, 2));
    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 2));
    store.addPmuSample(makeHighPerfSample(3'000'000, 43, 1));

    SECTION("a migration between P-cores")
    {
        auto topology = makeSmtTopology();
        MigrationAnalyzer analyzer(store, topology);
        REQUIRE(analyzer.analyze().impacts[0].p_core_sibling == SiblingActivity::kUnknown);
    }

    SECTION("a topology without physical cores")
    {
        store.addMigration(makeMigration(4'500'000, 42, 2, 12));
        store.addPmuSample(makeLowPerfSample(5'000'000, 42, 12));
        store.addPmuSample(makeLowPerfSample(6'000'000, 42, 12));

        auto topology = makeTestTopology();
        MigrationAnalyzer analyzer(store, topology);
        auto impacts = analyzer.analyze().impacts;
        REQUIRE(impacts[1].type == MigrationType::kPToE);
        REQUIRE(impacts[1].p_core_sibling == SiblingActivity::kUnknown);
    }

    SECTION("a migration without samples")
    {
        EventStore empty;
        empty.addMigration(makeMigration(1'000'000, 42, 4, 0));

        auto topology = makeSmtTopology();
        MigrationAnalyzer analyzer(empty, topology);
        REQUIRE(analyzer.analyze().impacts[0].p_core_sibling == SiblingActivity::kUnknown);
    }
}

TEST_CASE("MigrationAnalyzer averages the IPC change by the P-core sibling",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeSmtTopology();

    store.addPmuSample(makeLowPerfSample(1'000'000, 42, 4));
    store.addPmuSample(makeLowPerfSample(2'000'000, 42, 4));
    store.addMigration(makeMigration(2'500'000, 42, 4, 0));
    store.addPmuSample(makeHighPerfSample(3'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(4'000'000, 42, 0));
    addCpuSamples(store, 1, 3, 4, 1'000'000);

    store.addPmuSample(makeLowPerfSample(1'000'000, 44, 5));
    store.addPmuSample(makeLowPerfSample(2'000'000, 44, 5));
    store.addMigration(makeMigration(2'500'000, 44, 5, 2));
    store.addPmuSample(makeHighPerfSample(3'000'000, 44, 2));
    store.addPmuSample(makePmuSample(4'000'000, 44, 2, 3'000'000, 1'000'000, 0, 1000, 0));
    store.addPmuSample(makeLowPerfSample(11'000'000, 45, 5));
    store.addPmuSample(makeLowPerfSample(12'000'000, 45, 5));
    store.addMigration(makeMigration(12'500'000, 45, 5, 2));
    store.addPmuSample(makeHighPerfSample(13'000'000, 45, 2));
    store.addPmuSample(makePmuSample(14'000'000, 45, 2, 4'000'000, 1'000'000, 0, 1000, 0));
    addCpuSamples(store, 3, 3, 4, 1'000);
    addCpuSamples(store, 3, 13, 14, 1'000);

    MigrationAnalyzer analyzer(store, topology);

    SECTION("idle and busy siblings are counted apart")
    {
        auto stats = analyzer.analyze().sibling_stats;

        REQUIRE(stats.size() == 2);
        REQUIRE(stats[0].type == MigrationType::kEToP);
        REQUIRE(stats[0].p_core_sibling == SiblingActivity::kIdle);
        REQUIRE(stats[0].count == 2);
        REQUIRE(stats[0].avg_ipc_delta == Approx(((3.0 - 1.0) + (4.0 - 1.0)) / 2.0));
        REQUIRE(stats[1].p_core_sibling == SiblingActivity::kBusy);
        REQUIRE(stats[1].count == 1);
        REQUIRE(stats[1].avg_ipc_delta == Approx(2.0 - 1.0));
    }

    SECTION("migrations below the confidence threshold are left out")
    {
        analyzer.setMinConfidence(1.1);
        REQUIRE(analyzer.analyze().sibling_stats.empty());
    }

    SECTION("a topology without physical cores has no sibling statistics")
    {
        auto plain = makeTestTopology();
        MigrationAnalyzer without_cores(store, plain);
        REQUIRE(without_cores.analyze().sibling_stats.empty());
    }
}

TEST_CASE("MigrationAnalyzer measures the speed change in instructions per second",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    auto timed = [](std::uint64_t timestamp_ns, CpuId cpu, std::uint64_t instructions,
                    std::uint64_t running_ns)
    {
        auto sample = makePmuSample(timestamp_ns, 42, cpu, instructions, 1'000'000, 0, 1000, 0);
        sample.running_ns = running_ns;
        return sample;
    };

    store.addPmuSample(timed(1'000'000, 12, 1'000'000, 500'000));
    store.addPmuSample(timed(2'000'000, 12, 1'000'000, 500'000));
    store.addMigration(makeMigration(2'500'000, 42, 12, 0));
    store.addPmuSample(timed(3'000'000, 0, 1'500'000, 250'000));
    store.addPmuSample(timed(4'000'000, 0, 1'500'000, 250'000));

    SECTION("the clock speed counts as well as IPC")
    {
        MigrationAnalyzer analyzer(store, topology);
        auto result = analyzer.analyze();
        const auto& impact = result.impacts[0];

        REQUIRE(impact.ipc_delta == Approx(0.5));
        REQUIRE(impact.speed_change.value() == Approx((6e9 / 2e9) - 1.0));
    }

    SECTION("the change is unknown when the thread did not run before")
    {
        EventStore idle_before;
        idle_before.addPmuSample(timed(1'000'000, 12, 0, 0));
        idle_before.addPmuSample(timed(2'000'000, 12, 0, 0));
        idle_before.addMigration(makeMigration(2'500'000, 42, 12, 0));
        idle_before.addPmuSample(timed(3'000'000, 0, 1'500'000, 250'000));
        idle_before.addPmuSample(timed(4'000'000, 0, 1'500'000, 250'000));

        MigrationAnalyzer analyzer(idle_before, topology);
        REQUIRE_FALSE(analyzer.analyze().impacts[0].speed_change.has_value());
    }
}

TEST_CASE("MigrationAnalyzer averages the speed change per type and sibling",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeSmtTopology();

    auto timed =
        [](std::uint64_t timestamp_ns, std::uint32_t tid, CpuId cpu, std::uint64_t instructions)
    {
        auto sample = makePmuSample(timestamp_ns, tid, cpu, instructions, 1'000'000, 0, 1000, 0);
        sample.running_ns = 500'000;
        return sample;
    };

    store.addPmuSample(timed(1'000'000, 42, 4, 1'000'000));
    store.addPmuSample(timed(2'000'000, 42, 4, 1'000'000));
    store.addMigration(makeMigration(2'500'000, 42, 4, 0));
    store.addPmuSample(timed(3'000'000, 42, 0, 3'000'000));
    store.addPmuSample(timed(4'000'000, 42, 0, 3'000'000));
    store.addPmuSample(timed(1'000'000, 44, 5, 1'000'000));
    store.addPmuSample(timed(2'000'000, 44, 5, 1'000'000));
    store.addMigration(makeMigration(2'500'000, 44, 5, 2));
    store.addPmuSample(timed(3'000'000, 44, 2, 2'000'000));
    store.addPmuSample(timed(4'000'000, 44, 2, 2'000'000));
    addCpuSamples(store, 1, 3, 4, 1'000);
    addCpuSamples(store, 3, 3, 4, 1'000);

    MigrationAnalyzer analyzer(store, topology);
    auto result = analyzer.analyze();

    REQUIRE(result.type_stats.size() == 1);

    auto expected = std::sqrt(3.0 * 2.0) - 1.0;
    REQUIRE(result.type_stats[0].avg_speed_change.value() == Approx(expected));
    REQUIRE(result.sibling_stats.size() == 1);
    REQUIRE(result.sibling_stats[0].avg_speed_change.value() == Approx(expected));

    SECTION("migrations with an unknown speed change are left out of the average")
    {
        store.addPmuSample(makePmuSample(11'000'000, 46, 4, 0, 0, 0, 0, 0));
        store.addMigration(makeMigration(11'500'000, 46, 4, 0));
        store.addPmuSample(timed(12'000'000, 46, 0, 3'000'000));
        store.addPmuSample(timed(13'000'000, 46, 0, 3'000'000));
        addCpuSamples(store, 1, 12, 13, 1'000);

        auto with_unknown = MigrationAnalyzer(store, topology).analyze();
        REQUIRE(with_unknown.type_stats[0].count == 3);
        REQUIRE(with_unknown.type_stats[0].avg_speed_change.value() == Approx(expected));
        REQUIRE(with_unknown.sibling_stats[0].count == 3);
        REQUIRE(with_unknown.sibling_stats[0].avg_speed_change.value() == Approx(expected));
    }
}

TEST_CASE("MigrationAnalyzer averages speed changes as a geometric mean",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    auto timed =
        [](std::uint64_t timestamp_ns, std::uint32_t tid, CpuId cpu, std::uint64_t instructions)
    {
        auto sample = makePmuSample(timestamp_ns, tid, cpu, instructions, 1'000'000, 0, 1000, 0);
        sample.running_ns = 500'000;
        return sample;
    };

    store.addPmuSample(timed(1'000'000, 42, 12, 1'000'000));
    store.addPmuSample(timed(2'000'000, 42, 12, 1'000'000));
    store.addMigration(makeMigration(2'500'000, 42, 12, 0));
    store.addPmuSample(timed(3'000'000, 42, 0, 2'000'000));
    store.addPmuSample(timed(4'000'000, 42, 0, 2'000'000));

    SECTION("twice as fast and half as fast cancel out")
    {
        store.addPmuSample(timed(1'000'000, 44, 13, 2'000'000));
        store.addPmuSample(timed(2'000'000, 44, 13, 2'000'000));
        store.addMigration(makeMigration(2'500'000, 44, 13, 1));
        store.addPmuSample(timed(3'000'000, 44, 1, 1'000'000));
        store.addPmuSample(timed(4'000'000, 44, 1, 1'000'000));

        auto result = MigrationAnalyzer(store, topology).analyze();
        REQUIRE(result.type_stats[0].count == 2);
        REQUIRE(result.type_stats[0].avg_speed_change.value() == Approx(0.0).margin(1e-12));
    }

    SECTION("a thread that does no work after a migration has no known speed change")
    {
        store.addPmuSample(timed(1'000'000, 44, 13, 2'000'000));
        store.addPmuSample(timed(2'000'000, 44, 13, 2'000'000));
        store.addMigration(makeMigration(2'500'000, 44, 13, 1));
        store.addPmuSample(timed(3'000'000, 44, 1, 0));
        store.addPmuSample(timed(4'000'000, 44, 1, 0));

        auto result = MigrationAnalyzer(store, topology).analyze();
        auto idle_after = std::ranges::find_if(result.impacts,
                                               [](const auto& impact)
                                               {
                                                   return impact.event.tid == 44;
                                               });

        REQUIRE(idle_after != result.impacts.end());
        REQUIRE_FALSE(idle_after->speed_change.has_value());
        REQUIRE(result.type_stats[0].avg_speed_change.value() == Approx(1.0));
    }
}

TEST_CASE("MigrationAnalyzer has no timelines without events", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();
    MigrationAnalyzer analyzer(store, topology);

    REQUIRE(analyzer.analyze().thread_timelines.empty());
}

TEST_CASE("MigrationAnalyzer builds aligned per-thread timelines", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 0));
    store.addMigration(makeMigration(2'500'000, 42, 0, 12));
    store.addPmuSample(makeLowPerfSample(3'000'000, 42, 12));
    store.addPmuSample(makeLowPerfSample(4'000'000, 42, 12));

    store.addMigration(makeMigration(3'500'000, 43, 12, 0));

    store.addPmuSample(makeHighPerfSample(1'500'000, 44, 0));
    store.addPmuSample(makeHighPerfSample(2'500'000, 44, 0));

    MigrationAnalyzer analyzer(store, topology);
    analyzer.setWindowSize(1'000'000);
    auto timelines = analyzer.analyze().thread_timelines;

    REQUIRE(timelines.size() == 3);
    REQUIRE(timelines[0].tid == 42);
    REQUIRE(timelines[1].tid == 43);
    REQUIRE(timelines[2].tid == 44);

    SECTION("every timeline covers the recorded range with the same windows")
    {
        for (const auto& timeline : timelines)
        {
            REQUIRE(timeline.windows.size() == 4);
            REQUIRE(timeline.windows.front().start_ns == 1'000'000);
            REQUIRE(timeline.windows.back().end_ns == 4'000'001);
        }
    }

    SECTION("windows count the thread's migrations")
    {
        REQUIRE(timelines[0].windows[1].p_to_e_migrations == 1);
        REQUIRE(timelines[1].windows[2].e_to_p_migrations == 1);
    }

    SECTION("windows measure the thread's rates where it was sampled")
    {
        REQUIRE(timelines[0].windows[0].rates->ipc == Approx(2.0));
        REQUIRE(timelines[0].windows[1].rates->ipc == Approx(1.0));
        REQUIRE_FALSE(timelines[1].windows[0].rates.has_value());
        REQUIRE(timelines[2].windows[0].rates->ipc == Approx(2.0));
        REQUIRE_FALSE(timelines[2].windows[2].rates.has_value());
    }
}

TEST_CASE("MigrationAnalyzer uses the configured window size", "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(5'000'000, 42, 0));

    SECTION("default window covers the whole range")
    {
        MigrationAnalyzer analyzer(store, topology);
        REQUIRE(analyzer.analyze().thread_timelines[0].windows.size() == 1);
    }

    SECTION("custom window splits the range")
    {
        MigrationAnalyzer analyzer(store, topology);
        analyzer.setWindowSize(1'000'000);
        REQUIRE(analyzer.analyze().thread_timelines[0].windows.size() == 5);
    }
}

TEST_CASE("MigrationAnalyzer timelines extend to a migration after the last sample",
          "[analysis][MigrationAnalyzer]")
{
    EventStore store;
    auto topology = makeTestTopology();

    store.addPmuSample(makeHighPerfSample(1'000'000, 42, 0));
    store.addPmuSample(makeHighPerfSample(2'000'000, 42, 0));
    store.addMigration(makeMigration(3'500'000, 42, 0, 12));

    MigrationAnalyzer analyzer(store, topology);
    analyzer.setWindowSize(1'000'000);
    auto result = analyzer.analyze();
    const auto& windows = result.thread_timelines[0].windows;

    REQUIRE(windows.size() == 3);
    REQUIRE(windows.back().end_ns == 3'500'001);
    REQUIRE(windows.back().p_to_e_migrations == 1);
}
