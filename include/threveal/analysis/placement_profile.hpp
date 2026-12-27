/**
 *  @file       placement_profile.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Where each thread ran, and how fast it ran there.
 */

#ifndef THREVEAL_ANALYSIS_PLACEMENT_PROFILE_HPP_
#define THREVEAL_ANALYSIS_PLACEMENT_PROFILE_HPP_

#include "threveal/analysis/event_store.hpp"
#include "threveal/core/topology.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace threveal::analysis
{

/**
 *  The kind of core a thread ran on, and for a P-core, whether its sibling was busy.
 */
enum class Placement : std::uint8_t
{
    /**
     *  An E-core.
     */
    kECore = 0,

    /**
     *  A P-core whose sibling was busy less than half of the time.
     */
    kPCoreAlone = 1,

    /**
     *  A P-core whose sibling was busy at least half of the time.
     */
    kPCoreShared = 2,

    /**
     *  A P-core whose sibling's activity is not known.
     */
    kPCoreUnknown = 3,
};

/**
 *  Number of placements.
 */
inline constexpr std::size_t kPlacementCount = 4;

/**
 *  What a thread did in one placement.
 */
struct PlacementTime
{
    std::uint64_t running_ns = 0;
    std::uint64_t instructions = 0;
    std::uint64_t cycles = 0;

    /**
     *  Computes the instructions retired per second the thread ran here.
     *
     *  @return     Instructions per second, or std::nullopt if the thread did not run here.
     */
    [[nodiscard]] auto instructionsPerSecond() const noexcept -> std::optional<double>;
};

/**
 *  Where one thread ran, and what it did there.
 */
struct ThreadPlacement
{
    std::uint32_t tid = 0;
    std::array<PlacementTime, kPlacementCount> placements{};

    /**
     *  Returns what the thread did in one placement.
     *
     *  @param      placement  The placement.
     *  @return     The time and work of the thread there.
     */
    [[nodiscard]] auto at(Placement placement) const noexcept -> const PlacementTime&;
};

/**
 *  Works out where every thread ran, from its samples.
 *
 *  @param      store     The recorded samples.
 *  @param      topology  The CPU topology of the recording.
 *  @return     One entry per sampled thread, ordered by thread ID.
 */
[[nodiscard]] auto profilePlacement(const EventStore& store, const core::TopologyMap& topology)
    -> std::vector<ThreadPlacement>;

}  // namespace threveal::analysis

#endif  // THREVEAL_ANALYSIS_PLACEMENT_PROFILE_HPP_
