/**
 *  @file       recorder.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of process recording.
 */

#include "threveal/recorder/recorder.hpp"

#include "threveal/collection/cpu_sampler.hpp"
#include "threveal/collection/migration_tracker.hpp"
#include "threveal/collection/perf_event.hpp"
#include "threveal/collection/pmu_counter.hpp"
#include "threveal/collection/pmu_sampler.hpp"
#include "threveal/collection/thread_discovery.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/storage/recording.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stop_token>
#include <sys/resource.h>
#include <sys/types.h>
#include <system_error>
#include <utility>
#include <vector>

namespace threveal::recorder
{

namespace
{

constexpr auto kPollInterval = std::chrono::milliseconds(10);
constexpr auto kRescanInterval = std::chrono::milliseconds(10);

/**
 *  Raises the open-file limit to its maximum for as long as it exists.
 */
class RaisedOpenFileLimit
{
  public:
    RaisedOpenFileLimit() noexcept
    {
        if (getrlimit(RLIMIT_NOFILE, &original_) == 0 && original_.rlim_cur < original_.rlim_max)
        {
            rlimit raised = original_;
            raised.rlim_cur = original_.rlim_max;
            raised_ = setrlimit(RLIMIT_NOFILE, &raised) == 0;
        }
    }

    RaisedOpenFileLimit(const RaisedOpenFileLimit&) = delete;
    RaisedOpenFileLimit(RaisedOpenFileLimit&&) = delete;
    auto operator=(const RaisedOpenFileLimit&) -> RaisedOpenFileLimit& = delete;
    auto operator=(RaisedOpenFileLimit&&) -> RaisedOpenFileLimit& = delete;

    ~RaisedOpenFileLimit()
    {
        if (raised_)
        {
            setrlimit(RLIMIT_NOFILE, &original_);
        }
    }

  private:
    rlimit original_{};
    bool raised_ = false;
};

/**
 *  Collects PMU samples that arrive from many sampler threads at once.
 */
class SampleSink
{
  public:
    void add(const core::PmuSample& sample)
    {
        std::lock_guard lock(mutex_);
        samples_.push_back(sample);
    }

    [[nodiscard]] auto take() -> std::vector<core::PmuSample>
    {
        std::lock_guard lock(mutex_);
        return std::exchange(samples_, {});
    }

  private:
    std::mutex mutex_;
    std::vector<core::PmuSample> samples_;
};

/**
 *  One running PMU sampler per thread of the recorded process.
 */
class SamplerPool
{
  public:
    SamplerPool(SampleSink& sink, std::chrono::microseconds interval) noexcept
        : sink_(&sink), interval_(interval)
    {
    }

    /**
     *  Starts a sampler for every thread that does not have one yet.
     */
    void addThreads(std::span<const pid_t> tids)
    {
        for (auto tid : tids)
        {
            if (samplers_.contains(tid) || skipped_.contains(tid))
            {
                continue;
            }

            auto sampler = collection::PmuSampler::create(
                tid,
                [sink = sink_](const core::PmuSample& sample)
                {
                    sink->add(sample);
                },
                interval_, collection::CountedCode::kUserAndKernel);
            if (!sampler)
            {
                skipped_.insert(tid);
                continue;
            }

            // A running sampler must not move, so it is started only once it is in the map
            auto& placed = samplers_.emplace(tid, std::move(*sampler)).first->second;
            if (!placed.start())
            {
                samplers_.erase(tid);
                skipped_.insert(tid);
            }
        }
    }

    void stopAll() noexcept
    {
        for (auto& [tid, sampler] : samplers_)
        {
            sampler.stop();
        }
    }

  private:
    SampleSink* sink_;
    std::chrono::microseconds interval_;
    std::map<pid_t, collection::PmuSampler> samplers_;
    std::set<pid_t> skipped_;
};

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
 *  A cycle counter for everything that runs on each CPU.
 */
class CpuCycleCounters
{
  public:
    [[nodiscard]] auto open(std::span<const core::CpuId> cpus) -> bool
    {
        for (auto cpu : cpus)
        {
            auto counter = collection::PmuCounter::createForCpu(collection::PmuEventType::kCycles,
                                                                static_cast<int>(cpu));
            if (!counter || !counter->enable())
            {
                return false;
            }
            counters_.emplace_back(cpu, std::move(*counter));
        }
        return true;
    }

    [[nodiscard]] auto read() const -> std::optional<std::vector<std::uint64_t>>
    {
        std::vector<std::uint64_t> totals;
        for (const auto& [cpu, counter] : counters_)
        {
            auto value = counter.read();
            if (!value)
            {
                return std::nullopt;
            }
            totals.resize(std::max<std::size_t>(totals.size(), cpu + 1));
            totals[cpu] = *value;
        }
        return totals;
    }

  private:
    std::vector<std::pair<core::CpuId, collection::PmuCounter>> counters_;
};

/**
 *  Starts sampling how busy every CPU is, appending to the given samples.
 */
auto startCpuSampler(const core::TopologyMap& topology, CpuCycleCounters& counters,
                     std::vector<core::CpuSample>& samples, std::chrono::microseconds interval)
    -> std::expected<collection::CpuSampler, RecorderError>
{
    std::vector<core::CpuId> cpus(topology.getPCores().begin(), topology.getPCores().end());
    cpus.insert(cpus.end(), topology.getECores().begin(), topology.getECores().end());
    if (!counters.open(cpus))
    {
        return std::unexpected(RecorderError::kCpuCountersUnavailable);
    }

    auto sampler = collection::CpuSampler::create(
        cpus,
        [&counters](std::uint64_t)
        {
            return counters.read();
        },
        [&samples](const core::CpuSample& sample)
        {
            samples.push_back(sample);
        },
        interval);
    if (!sampler || !sampler->start())
    {
        return std::unexpected(RecorderError::kCpuCountersUnavailable);
    }
    return std::move(*sampler);
}

/**
 *  Collects events until the duration has passed, the process exits or a stop is requested.
 *
 *  @return     How long the process was recorded.
 */
auto collectUntilDone(collection::MigrationTracker& tracker, SamplerPool& samplers,
                      const RecorderOptions& options, const std::stop_token& stop)
    -> std::chrono::nanoseconds
{
    auto started = std::chrono::steady_clock::now();
    auto elapsed = [started]
    {
        return std::chrono::steady_clock::now() - started;
    };

    // Polling returns as soon as events arrive, so threads are rescanned on their own schedule
    auto next_rescan = std::chrono::steady_clock::now();
    while (!stop.stop_requested() && elapsed() < options.duration)
    {
        if (std::chrono::steady_clock::now() >= next_rescan)
        {
            auto tids = collection::listThreads(options.pid);
            if (!tids && tids.error() == std::errc::no_such_file_or_directory)
            {
                break;
            }

            // Other errors, such as running out of file descriptors, only skip this rescan
            if (tids)
            {
                samplers.addThreads(*tids);
            }
            next_rescan = std::chrono::steady_clock::now() + kRescanInterval;
        }

        // A failed poll, such as one interrupted by a signal, is retried on the next pass
        static_cast<void>(tracker.poll(kPollInterval));
    }

    auto recorded = elapsed();
    samplers.stopAll();
    tracker.stop();
    static_cast<void>(tracker.poll(std::chrono::milliseconds(0)));
    return recorded;
}

/**
 *  Adds events to the store in time order, so every insertion lands at the end.
 */
template <typename Event, typename Add>
void addInTimeOrder(std::vector<Event> events, Add add)
{
    std::ranges::sort(events, {}, &Event::timestamp_ns);
    for (const auto& event : events)
    {
        add(event);
    }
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

    RaisedOpenFileLimit open_file_limit;

    std::vector<core::MigrationEvent> migrations;
    auto tracker = startTracker(options.pid, migrations);
    if (!tracker)
    {
        return std::unexpected(tracker.error());
    }

    std::vector<core::CpuSample> cpu_samples;
    CpuCycleCounters cpu_counters;
    auto cpu_sampler =
        startCpuSampler(*topology, cpu_counters, cpu_samples, options.sample_interval);
    if (!cpu_sampler)
    {
        return std::unexpected(cpu_sampler.error());
    }

    SampleSink sink;
    SamplerPool samplers(sink, options.sample_interval);
    auto duration = collectUntilDone(*tracker, samplers, options, stop);
    cpu_sampler->stop();

    storage::Recording recording{
        .topology = std::move(*topology),
        .duration_ns = static_cast<std::uint64_t>(duration.count()),
        .events = {},
    };
    addInTimeOrder(std::move(migrations),
                   [&recording](const core::MigrationEvent& migration)
                   {
                       recording.events.addMigration(migration);
                   });
    addInTimeOrder(sink.take(),
                   [&recording](const core::PmuSample& sample)
                   {
                       recording.events.addPmuSample(sample);
                   });
    addInTimeOrder(std::move(cpu_samples),
                   [&recording](const core::CpuSample& sample)
                   {
                       recording.events.addCpuSample(sample);
                   });
    return recording;
}

}  // namespace threveal::recorder
