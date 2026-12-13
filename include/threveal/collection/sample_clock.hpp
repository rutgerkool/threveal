/**
 *  @file       sample_clock.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  The clock that timestamps samples.
 */

#ifndef THREVEAL_COLLECTION_SAMPLE_CLOCK_HPP_
#define THREVEAL_COLLECTION_SAMPLE_CLOCK_HPP_

#include <cstdint>
#include <time.h>

namespace threveal::collection
{

/**
 *  Gets the current timestamp in nanoseconds since boot.
 *
 *  @return     Nanoseconds since boot.
 */
[[nodiscard]] inline auto sampleTimestampNs() noexcept -> std::uint64_t
{
    timespec ts{};

    // CLOCK_MONOTONIC matches bpf_ktime_get_ns() used in eBPF programs
    clock_gettime(CLOCK_MONOTONIC, &ts);

    constexpr std::uint64_t kNsPerSecond = 1'000'000'000ULL;
    return (static_cast<std::uint64_t>(ts.tv_sec) * kNsPerSecond) +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

}  // namespace threveal::collection

#endif  // THREVEAL_COLLECTION_SAMPLE_CLOCK_HPP_
