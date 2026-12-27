/**
 *  @file       placement_profile.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the placement profile.
 */

#include "threveal/analysis/placement_profile.hpp"

#include <cstddef>
#include <optional>

namespace threveal::analysis
{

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

}  // namespace threveal::analysis
