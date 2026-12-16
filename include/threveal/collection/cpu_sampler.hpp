/**
 *  @file       cpu_sampler.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Periodic sampling of how busy each CPU is.
 */

#ifndef THREVEAL_COLLECTION_CPU_SAMPLER_HPP_
#define THREVEAL_COLLECTION_CPU_SAMPLER_HPP_

#include "threveal/collection/pmu_counter.hpp"
#include "threveal/core/errors.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <thread>
#include <vector>

namespace threveal::collection
{

/**
 *  Samples the cycles of everything that runs on a set of CPUs, all from one thread.
 */
class CpuSampler
{
  public:
    /**
     *  Callback type for delivering CPU samples.
     */
    using SampleCallback = std::function<void(const core::CpuSample&)>;

    /**
     *  Minimum allowed sampling interval.
     */
    static constexpr auto kMinInterval = std::chrono::microseconds(100);

    /**
     *  Opens a cycle counter on each CPU.
     *
     *  @param      cpus      The CPUs to sample.
     *  @param      callback  Function to receive CPU samples, called on the sampling thread.
     *  @param      interval  Time between samples.
     *  @return     A CpuSampler on success, or PmuError on failure.
     */
    [[nodiscard]] static auto create(std::span<const core::CpuId> cpus, SampleCallback callback,
                                     std::chrono::microseconds interval)
        -> std::expected<CpuSampler, core::PmuError>;

    /**
     *  Destroys the sampler, stopping sampling if running.
     */
    ~CpuSampler();

    /**
     *  Move constructor.
     *
     *  @param      other  Sampler to move from.
     */
    CpuSampler(CpuSampler&& other) noexcept = default;

    CpuSampler(const CpuSampler&) = delete;
    auto operator=(const CpuSampler&) -> CpuSampler& = delete;
    auto operator=(CpuSampler&&) -> CpuSampler& = delete;

    /**
     *  Starts sampling on a new thread.
     *
     *  @return     Success, or PmuError if already running or a counter cannot be enabled.
     */
    [[nodiscard]] auto start() -> std::expected<void, core::PmuError>;

    /**
     *  Stops sampling and waits for the sampling thread to finish.
     */
    void stop() noexcept;

  private:
    /**
     *  The counter of one CPU and its value at the previous sample.
     */
    struct CpuCounter
    {
        core::CpuId cpu;
        PmuCounter counter;
        std::uint64_t previous = 0;
    };

    /**
     *  Everything the sampling thread uses, kept in one place that does not move.
     */
    struct State
    {
        std::vector<CpuCounter> counters;
        SampleCallback callback;
        std::chrono::microseconds interval;
    };

    explicit CpuSampler(std::unique_ptr<State> state) noexcept;

    static void samplingLoop(State& state, const std::stop_token& stop);

    std::unique_ptr<State> state_;
    std::jthread thread_;
};

}  // namespace threveal::collection

#endif  // THREVEAL_COLLECTION_CPU_SAMPLER_HPP_
