/**
 *  @file       cpu_sampler.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of periodic CPU sampling.
 */

#include "threveal/collection/cpu_sampler.hpp"

#include "threveal/collection/sample_clock.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <thread>
#include <utility>

namespace threveal::collection
{

CpuSampler::CpuSampler(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}

CpuSampler::~CpuSampler()
{
    stop();
}

auto CpuSampler::create(std::span<const core::CpuId> cpus, ActivityReader reader,
                        SampleCallback callback, std::chrono::microseconds interval)
    -> std::optional<CpuSampler>
{
    if (!reader || !callback)
    {
        return std::nullopt;
    }

    return CpuSampler{std::make_unique<State>(State{
        .cpus = {cpus.begin(), cpus.end()},
        .previous = std::vector<std::uint64_t>(cpus.size(), 0),
        .reader = std::move(reader),
        .callback = std::move(callback),
        .interval = std::max(interval, kMinInterval),
    })};
}

auto CpuSampler::start() -> bool
{
    if (!state_ || thread_.joinable())
    {
        return false;
    }

    auto totals = state_->reader(sampleTimestampNs());
    if (!totals)
    {
        return false;
    }

    for (std::size_t i = 0; i < state_->cpus.size(); ++i)
    {
        if (state_->cpus[i] >= totals->size())
        {
            return false;
        }

        state_->previous[i] = (*totals)[state_->cpus[i]];
    }

    thread_ = std::jthread(
        [state = state_.get()](const std::stop_token& stop)
        {
            samplingLoop(*state, stop);
        });

    return true;
}

void CpuSampler::stop() noexcept
{
    if (thread_.joinable())
    {
        thread_.request_stop();
        thread_.join();
    }
}

void CpuSampler::samplingLoop(State& state, const std::stop_token& stop)
{
    while (!stop.stop_requested())
    {
        std::this_thread::sleep_for(state.interval);

        auto timestamp = sampleTimestampNs();
        auto totals = state.reader(timestamp);
        if (!totals)
        {
            continue;
        }

        for (std::size_t i = 0; i < state.cpus.size(); ++i)
        {
            if (state.cpus[i] >= totals->size())
            {
                continue;
            }

            auto total = std::max((*totals)[state.cpus[i]], state.previous[i]);
            state.callback(core::CpuSample{
                .timestamp_ns = timestamp,
                .cpu_id = state.cpus[i],
                .busy_ns = total - state.previous[i],
            });

            state.previous[i] = total;
        }
    }
}

}  // namespace threveal::collection
