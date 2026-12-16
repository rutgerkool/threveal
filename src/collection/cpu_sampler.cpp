/**
 *  @file       cpu_sampler.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of periodic CPU sampling.
 */

#include "threveal/collection/cpu_sampler.hpp"

#include "threveal/collection/perf_event.hpp"
#include "threveal/collection/pmu_counter.hpp"
#include "threveal/collection/sample_clock.hpp"
#include "threveal/core/errors.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <chrono>
#include <expected>
#include <memory>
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

auto CpuSampler::create(std::span<const core::CpuId> cpus, SampleCallback callback,
                        std::chrono::microseconds interval)
    -> std::expected<CpuSampler, core::PmuError>
{
    if (!callback)
    {
        return std::unexpected(core::PmuError::kInvalidState);
    }

    auto state = std::make_unique<State>(State{
        .counters = {},
        .callback = std::move(callback),
        .interval = std::max(interval, kMinInterval),
    });
    state->counters.reserve(cpus.size());

    for (auto cpu : cpus)
    {
        auto counter = PmuCounter::createForCpu(PmuEventType::kCycles, static_cast<int>(cpu));
        if (!counter)
        {
            return std::unexpected(counter.error());
        }
        state->counters.push_back(CpuCounter{.cpu = cpu, .counter = std::move(*counter)});
    }

    return CpuSampler{std::move(state)};
}

auto CpuSampler::start() -> std::expected<void, core::PmuError>
{
    if (!state_ || thread_.joinable())
    {
        return std::unexpected(core::PmuError::kInvalidState);
    }

    for (auto& counter : state_->counters)
    {
        auto reset = counter.counter.reset();
        auto enabled = reset ? counter.counter.enable() : reset;
        if (!enabled)
        {
            return std::unexpected(enabled.error());
        }
        counter.previous = 0;
    }

    thread_ = std::jthread(
        [state = state_.get()](const std::stop_token& stop)
        {
            samplingLoop(*state, stop);
        });
    return {};
}

void CpuSampler::stop() noexcept
{
    if (thread_.joinable())
    {
        thread_.request_stop();
        thread_.join();
    }

    if (state_)
    {
        // A counter that fails to stop is closed with the sampler anyway
        for (const auto& counter : state_->counters)
        {
            auto disabled = counter.counter.disable();
            static_cast<void>(disabled);
        }
    }
}

void CpuSampler::samplingLoop(State& state, const std::stop_token& stop)
{
    while (!stop.stop_requested())
    {
        auto timestamp = sampleTimestampNs();
        for (auto& counter : state.counters)
        {
            auto value = counter.counter.read();
            if (!value)
            {
                continue;
            }

            // Counters keep counting from start(), so each sample is the change since the last
            state.callback(core::CpuSample{
                .timestamp_ns = timestamp,
                .cpu_id = counter.cpu,
                .cycles = *value - counter.previous,
            });
            counter.previous = *value;
        }

        std::this_thread::sleep_for(state.interval);
    }
}

}  // namespace threveal::collection
