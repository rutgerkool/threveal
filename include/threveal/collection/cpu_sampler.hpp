/**
 *  @file       cpu_sampler.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Periodic sampling of how busy each CPU is.
 */

#ifndef THREVEAL_COLLECTION_CPU_SAMPLER_HPP_
#define THREVEAL_COLLECTION_CPU_SAMPLER_HPP_

#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <thread>
#include <vector>

namespace threveal::collection
{

/**
 *  Samples how busy each of a set of CPUs was, all from one thread.
 */
class CpuSampler
{
  public:
    /**
     *  Callback type for delivering CPU samples.
     */
    using SampleCallback = std::function<void(const core::CpuSample&)>;

    /**
     *  Reads a running total of how busy every CPU is, indexed by CPU ID, at the given time.
     */
    using ActivityReader =
        std::function<std::optional<std::vector<std::uint64_t>>(std::uint64_t now_ns)>;

    /**
     *  Minimum allowed sampling interval.
     */
    static constexpr auto kMinInterval = std::chrono::microseconds(100);

    /**
     *  Creates a sampler for the given CPUs.
     *
     *  @param      cpus      The CPUs to sample.
     *  @param      reader    Reads the running totals, called on the sampling thread.
     *  @param      callback  Function to receive CPU samples, called on the sampling thread.
     *  @param      interval  Time between samples.
     *  @return     A CpuSampler
     */
    [[nodiscard]] static auto create(std::span<const core::CpuId> cpus, ActivityReader reader,
                                     SampleCallback callback, std::chrono::microseconds interval)
        -> std::optional<CpuSampler>;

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
     *  @return     False if already running, or if the totals cannot be read for every CPU.
     */
    [[nodiscard]] auto start() -> bool;

    /**
     *  Stops sampling and waits for the sampling thread to finish.
     */
    void stop() noexcept;

  private:
    /**
     *  Everything the sampling thread uses, kept in one place that does not move.
     */
    struct State
    {
        std::vector<core::CpuId> cpus;
        std::vector<std::uint64_t> previous;
        ActivityReader reader;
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
