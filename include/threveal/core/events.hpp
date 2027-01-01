/**
 *  @file       events.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Event data structures for migration tracking and PMU sampling.
 */

#ifndef THREVEAL_CORE_EVENTS_HPP_
#define THREVEAL_CORE_EVENTS_HPP_

#include "threveal/core/types.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace threveal::core
{

class TopologyMap;

/**
 *  Maximum length of a process/thread command name.
 */
inline constexpr std::size_t kMaxCommLength = 16;

/**
 *  Classification of migration events by source and destination core types.
 */
enum class MigrationType : std::uint8_t
{
    /**
     *  Migration type could not be determined.
     */
    kUnknown = 0,

    /**
     *  Migration from P-core to P-core.
     */
    kPToP = 1,

    /**
     *  Migration from P-core to E-core
     */
    kPToE = 2,

    /**
     *  Migration from E-core to P-core
     */
    kEToP = 3,

    /**
     *  Migration from E-core to E-core.
     */
    kEToE = 4,
};

/**
 *  Converts a MigrationType to its human-readable string representation.
 *
 *  @param      type  The migration type to convert.
 *  @return     A string view containing "P→P", "P→E", "E→P", "E→E", or "Unknown".
 */
[[nodiscard]] constexpr auto toString(MigrationType type) noexcept -> std::string_view
{
    switch (type)
    {
        case MigrationType::kPToP:
            return "P→P";
        case MigrationType::kPToE:
            return "P→E";
        case MigrationType::kEToP:
            return "E→P";
        case MigrationType::kEToE:
            return "E→E";
        case MigrationType::kUnknown:
            return "Unknown";
    }

    return "Invalid";
}

/**
 *  Represents a scheduler migration event captured from the kernel.
 */
struct MigrationEvent
{
    /**
     *  Timestamp when the migration occurred
     */
    std::uint64_t timestamp_ns;

    /**
     *  Process ID of the migrated task.
     */
    std::uint32_t pid;

    /**
     *  Thread ID of the migrated task.
     */
    std::uint32_t tid;

    /**
     *  Source CPU ID
     */
    CpuId src_cpu;

    /**
     *  Destination CPU ID
     */
    CpuId dst_cpu;

    /**
     *  Command name of the migrated task
     */
    std::array<char, kMaxCommLength> comm;

    /**
     *  Returns the command name as a string view.
     *
     *  @return     A string view of the command name
     */
    [[nodiscard]] auto commAsStringView() const noexcept -> std::string_view
    {
        // Find null terminator or use full length
        auto len = std::char_traits<char>::length(comm.data());
        return {comm.data(), std::min(len, comm.size())};
    }
};

/**
 *  Represents a hardware performance counter sample.
 */
struct PmuSample
{
    /**
     *  Timestamp when the sample was collected
     */
    std::uint64_t timestamp_ns;

    /**
     *  Thread ID this sample belongs to.
     */
    std::uint32_t tid;

    /**
     *  CPU ID where the thread was running when sampled.
     */
    CpuId cpu_id;

    /**
     *  Number of retired instructions since last sample.
     */
    std::uint64_t instructions;

    /**
     *  Number of CPU cycles elapsed since last sample.
     */
    std::uint64_t cycles;

    /**
     *  Number of last-level cache misses since last sample.
     */
    std::uint64_t llc_misses;

    /**
     *  Number of last-level cache references since last sample.
     */
    std::uint64_t llc_references;

    /**
     *  Number of branch mispredictions since last sample.
     */
    std::uint64_t branch_misses;

    /**
     *  Nanoseconds the thread ran on a CPU during the sampling interval.
     */
    std::uint64_t running_ns;

    /**
     *  Computes the IPC for this sample.
     *
     *  @return     IPC value, or 0.0 if cycles is zero.
     */
    [[nodiscard]] constexpr auto ipc() const noexcept -> double
    {
        if (cycles == 0)
        {
            return 0.0;
        }

        return static_cast<double>(instructions) / static_cast<double>(cycles);
    }

    /**
     *  Computes the LLC miss rate for this sample.
     *
     *  @return     Miss rate, or 0.0 if no references.
     */
    [[nodiscard]] constexpr auto llcMissRate() const noexcept -> double
    {
        if (llc_references == 0)
        {
            return 0.0;
        }

        return static_cast<double>(llc_misses) / static_cast<double>(llc_references);
    }

    /**
     *  Computes branch mispredictions per retired instruction.
     *
     *  @return     Branch misses per instruction, or 0.0 if no instructions.
     */
    [[nodiscard]] constexpr auto branchMissRate() const noexcept -> double
    {
        if (instructions == 0)
        {
            return 0.0;
        }

        return static_cast<double>(branch_misses) / static_cast<double>(instructions);
    }

    /**
     *  Computes the instructions retired per second the thread ran.
     *
     *  @return     Instructions per second, or 0.0 if the thread did not run.
     */
    [[nodiscard]] constexpr auto instructionsPerSecond() const noexcept -> double
    {
        constexpr double kNanosecondsPerSecond = 1e9;
        if (running_ns == 0)
        {
            return 0.0;
        }

        return static_cast<double>(instructions) * kNanosecondsPerSecond /
               static_cast<double>(running_ns);
    }

    /**
     *  Computes the average clock speed while the thread ran.
     *
     *  @return     Clock speed in GHz, or 0.0 if the thread did not run.
     */
    [[nodiscard]] constexpr auto clockGhz() const noexcept -> double
    {
        if (running_ns == 0)
        {
            return 0.0;
        }

        return static_cast<double>(cycles) / static_cast<double>(running_ns);
    }
};

/**
 *  Represents how busy one CPU was, whatever ran on it.
 */
struct CpuSample
{
    /**
     *  Timestamp when the sample was collected.
     */
    std::uint64_t timestamp_ns;

    /**
     *  CPU this sample belongs to.
     */
    CpuId cpu_id;

    /**
     *  Nanoseconds the CPU ran tasks other than its idle task since the last sample.
     */
    std::uint64_t busy_ns;
};

/**
 *  Classifies a migration event by determining source and destination core types.
 *
 *  @param      event     The migration event to classify.
 *  @param      topology  The topology map for core type lookups.
 *  @return     The classified migration type, or kUnknown if either CPU
 *              is not found in the topology map.
 */
[[nodiscard]] auto classifyMigration(const MigrationEvent& event, const TopologyMap& topology)
    -> MigrationType;

}  // namespace threveal::core

#endif  // THREVEAL_CORE_EVENTS_HPP_
