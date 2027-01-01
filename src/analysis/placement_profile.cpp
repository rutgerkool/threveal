/**
 *  @file       placement_profile.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the placement profile.
 */

#include "threveal/analysis/placement_profile.hpp"

#include "threveal/analysis/event_store.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace threveal::analysis
{

namespace
{

constexpr double kSharedBusyShare = 0.5;
constexpr double kMinCoveredShare = 0.5;

/**
 *  Computes which share of a time range a CPU was busy, from its time-ordered samples.
 *
 *  @return     The busy share, or std::nullopt if the samples cover less than half the range.
 */
auto busyShare(std::span<const core::CpuSample> samples, std::uint64_t start_ns,
               std::uint64_t end_ns) -> std::optional<double>
{
    auto first = std::ranges::upper_bound(samples, start_ns, {}, &core::CpuSample::timestamp_ns);
    auto index = std::max<std::size_t>(static_cast<std::size_t>(first - samples.begin()), 1);

    double busy_ns = 0.0;
    double covered_ns = 0.0;
    for (; index < samples.size() && samples[index - 1].timestamp_ns < end_ns; ++index)
    {
        auto from = samples[index - 1].timestamp_ns;
        auto to = samples[index].timestamp_ns;
        auto overlap_from = std::max(from, start_ns);
        auto overlap_to = std::min(to, end_ns);
        if (overlap_to <= overlap_from)
        {
            continue;
        }

        auto overlap = static_cast<double>(overlap_to - overlap_from);
        busy_ns +=
            static_cast<double>(samples[index].busy_ns) * overlap / static_cast<double>(to - from);
        covered_ns += overlap;
    }

    if (covered_ns < kMinCoveredShare * static_cast<double>(end_ns - start_ns))
    {
        return std::nullopt;
    }

    return busy_ns / covered_ns;
}

/**
 *  Decides where a thread ran during one sample interval.
 */
auto placementOf(core::CpuId cpu, std::uint64_t start_ns, std::uint64_t end_ns,
                 const core::TopologyMap& topology,
                 const std::unordered_map<core::CpuId, std::vector<core::CpuSample>>& by_cpu)
    -> std::optional<Placement>
{
    auto type = topology.getCoreType(cpu);
    if (!type)
    {
        return std::nullopt;
    }

    if (*type == core::CoreType::kECore)
    {
        return Placement::kECore;
    }

    auto sibling = topology.smtSiblingOf(cpu);
    auto samples = sibling ? by_cpu.find(*sibling) : by_cpu.end();
    if (samples == by_cpu.end())
    {
        return Placement::kPCoreUnknown;
    }

    auto share = busyShare(samples->second, start_ns, end_ns);
    if (!share)
    {
        return Placement::kPCoreUnknown;
    }

    return (*share >= kSharedBusyShare) ? Placement::kPCoreShared : Placement::kPCoreAlone;
}

}  // namespace

auto PlacementTime::instructionsPerSecond() const noexcept -> std::optional<double>
{
    constexpr double kNanosecondsPerSecond = 1e9;
    if (running_ns == 0)
    {
        return std::nullopt;
    }

    return static_cast<double>(instructions) * kNanosecondsPerSecond /
           static_cast<double>(running_ns);
}

auto ThreadPlacement::at(Placement placement) const noexcept -> const PlacementTime&
{
    return placements.at(static_cast<std::size_t>(placement));
}

auto profilePlacement(const EventStore& store, const core::TopologyMap& topology)
    -> std::vector<ThreadPlacement>
{
    std::unordered_map<core::CpuId, std::vector<core::CpuSample>> by_cpu;
    for (const auto& sample : store.allCpuSamples())
    {
        by_cpu[sample.cpu_id].push_back(sample);
    }

    std::map<std::uint32_t, ThreadPlacement> by_thread;
    std::unordered_map<std::uint32_t, std::uint64_t> previous_ns;
    for (const auto& sample : store.allPmuSamples())
    {
        auto previous = previous_ns.find(sample.tid);
        if (previous == previous_ns.end())
        {
            previous_ns.emplace(sample.tid, sample.timestamp_ns);
            continue;
        }

        auto start_ns = std::exchange(previous->second, sample.timestamp_ns);
        auto placement =
            placementOf(sample.cpu_id, start_ns, sample.timestamp_ns, topology, by_cpu);
        if (!placement || sample.timestamp_ns <= start_ns)
        {
            continue;
        }

        auto& thread = by_thread[sample.tid];
        thread.tid = sample.tid;
        auto& time = thread.placements.at(static_cast<std::size_t>(*placement));
        time.running_ns += sample.running_ns;
        time.instructions += sample.instructions;
        time.cycles += sample.cycles;
    }

    std::vector<ThreadPlacement> profile;
    profile.reserve(by_thread.size());
    for (auto& [tid, thread] : by_thread)
    {
        profile.push_back(thread);
    }

    return profile;
}

}  // namespace threveal::analysis
