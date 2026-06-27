/**
 *  @file       recorder.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of process recording.
 */

#include "threveal/recorder/recorder.hpp"

#include "threveal/collection/migration_tracker.hpp"
#include "threveal/collection/thread_discovery.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/storage/recording.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <stop_token>
#include <sys/types.h>
#include <utility>
#include <vector>

namespace threveal::recorder
{

namespace
{

constexpr auto kPollInterval = std::chrono::milliseconds(10);

/**
 *  Creates a migration tracker for one process that appends to the given events.
 */
auto startTracker(pid_t pid, std::vector<core::MigrationEvent>& migrations)
    -> std::expected<collection::MigrationTracker, RecorderError>
{
    auto tracker = collection::MigrationTracker::create(
        [&migrations](const core::MigrationEvent& migration)
        {
            migrations.push_back(migration);
        });
    if (!tracker || !tracker->setTargetPid(static_cast<std::uint32_t>(pid)) || !tracker->start())
    {
        return std::unexpected(RecorderError::kTrackerUnavailable);
    }
    return std::move(*tracker);
}

/**
 *  Collects migrations until the duration has passed, the process exits or a stop is requested.
 *
 *  @return     How long the process was recorded.
 */
auto collectUntilDone(collection::MigrationTracker& tracker, const RecorderOptions& options,
                      const std::stop_token& stop) -> std::chrono::nanoseconds
{
    auto started = std::chrono::steady_clock::now();
    auto elapsed = [started]
    {
        return std::chrono::steady_clock::now() - started;
    };

    while (!stop.stop_requested() && elapsed() < options.duration &&
           collection::listThreads(options.pid))
    {
        // A failed poll, such as one interrupted by a signal, is retried on the next pass
        static_cast<void>(tracker.poll(kPollInterval));
    }

    auto recorded = elapsed();
    tracker.stop();
    static_cast<void>(tracker.poll(std::chrono::milliseconds(0)));
    return recorded;
}

}  // namespace

auto recordProcess(const RecorderOptions& options, const std::stop_token& stop)
    -> std::expected<storage::Recording, RecorderError>
{
    if (!collection::listThreads(options.pid))
    {
        return std::unexpected(RecorderError::kProcessNotFound);
    }

    auto topology = core::TopologyMap::loadFromSysfs();
    if (!topology)
    {
        return std::unexpected(RecorderError::kTopologyUnavailable);
    }

    std::vector<core::MigrationEvent> migrations;
    auto tracker = startTracker(options.pid, migrations);
    if (!tracker)
    {
        return std::unexpected(tracker.error());
    }

    auto duration = collectUntilDone(*tracker, options, stop);

    storage::Recording recording{
        .topology = std::move(*topology),
        .duration_ns = static_cast<std::uint64_t>(duration.count()),
        .events = {},
    };
    for (const auto& migration : migrations)
    {
        recording.events.addMigration(migration);
    }
    return recording;
}

}  // namespace threveal::recorder
