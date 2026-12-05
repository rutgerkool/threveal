/**
 *  @file       perf_event.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the shared perf_event_open() helpers.
 */

#include "threveal/collection/perf_event.hpp"

#include "threveal/core/errors.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <linux/perf_event.h>
#include <optional>
#include <string_view>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

namespace threveal::collection
{

namespace
{

/**
 *  Core PMUs exposed by the kernel on hybrid Intel CPUs.
 */
constexpr std::array<std::string_view, kMaxCorePmus> kHybridCorePmus = {"cpu_core", "cpu_atom"};

/**
 *  Places a PMU type in the upper config bits, where the kernel reads it as the
 *  PMU that should count a hardware event.
 */
constexpr auto encodePmuType(std::uint32_t pmu_type) noexcept -> std::uint64_t
{
    return static_cast<std::uint64_t>(pmu_type) << PERF_PMU_TYPE_SHIFT;
}

/**
 *  Configures a perf_event_attr structure for a hardware event.
 *
 *  @param      config    The PERF_COUNT_HW_* constant for the desired event.
 *  @param      pmu_type  The PMU that should count the event.
 *  @param      code      The code to count.
 *  @return     Configured perf_event_attr structure ready for perf_event_open().
 */
auto makeHardwareEventAttr(std::uint64_t config, std::uint32_t pmu_type, CountedCode code)
    -> perf_event_attr
{
    perf_event_attr attr{};

    // Zero-initialize to ensure all fields have defined values
    std::memset(&attr, 0, sizeof(attr));

    attr.type = PERF_TYPE_HARDWARE;

    // Required for kernel version compatibility
    attr.size = sizeof(attr);

    // The hardware event
    attr.config = config | encodePmuType(pmu_type);

    // Start disabled so caller can set up multiple counters before enabling
    attr.disabled = 1;

    // Counting the kernel needs elevated privileges, so it is only done when asked for
    attr.exclude_kernel = (code == CountedCode::kUser) ? 1 : 0;
    attr.exclude_hv = 1;

    return attr;
}

/**
 *  Reads the numeric type of a PMU from its sysfs directory.
 *
 *  @param      pmu_dir  The PMU's directory under the event source directory.
 *  @return     The PMU type, or std::nullopt if the PMU does not exist.
 */
auto readPmuType(const std::filesystem::path& pmu_dir) -> std::optional<std::uint32_t>
{
    std::ifstream file(pmu_dir / "type");
    std::uint32_t type = 0;
    if (!(file >> type))
    {
        return std::nullopt;
    }
    return type;
}

}  // namespace

auto perfEventOpen(perf_event_attr* attr, pid_t pid, int cpu, int group_fd, unsigned long flags)
    -> int
{
    return static_cast<int>(syscall(SYS_perf_event_open, attr, pid, cpu, group_fd, flags));
}

auto makeEventAttr(PmuEventType event, std::uint32_t pmu_type, CountedCode code) -> perf_event_attr
{
    switch (event)
    {
        case PmuEventType::kCycles:

            // Total CPU cycles elapsed
            return makeHardwareEventAttr(PERF_COUNT_HW_CPU_CYCLES, pmu_type, code);

        case PmuEventType::kInstructions:

            // Retired instructions
            return makeHardwareEventAttr(PERF_COUNT_HW_INSTRUCTIONS, pmu_type, code);

        case PmuEventType::kBranchMisses:

            // Branch predictions that were incorrect
            return makeHardwareEventAttr(PERF_COUNT_HW_BRANCH_MISSES, pmu_type, code);

        case PmuEventType::kLlcReferences:

            // Last-level cache references
            return makeHardwareEventAttr(PERF_COUNT_HW_CACHE_REFERENCES, pmu_type, code);

        case PmuEventType::kLlcMisses:

            // Last-level cache misses
            return makeHardwareEventAttr(PERF_COUNT_HW_CACHE_MISSES, pmu_type, code);
    }

    // Unreachable if all enum cases handled, but provides safe fallback
    return makeHardwareEventAttr(PERF_COUNT_HW_CPU_CYCLES, pmu_type, code);
}

auto errnoToPmuError(int err) noexcept -> core::PmuError
{
    switch (err)
    {
        case EACCES:
        case EPERM:

            // User lacks CAP_PERFMON capability or perf_event_paranoid is too high.
            return core::PmuError::kPermissionDenied;

        case ENOENT:
        case ENODEV:
        case EOPNOTSUPP:

            // The requested event is not available on this CPU or kernel.
            return core::PmuError::kEventNotSupported;

        case ESRCH:
        case EINVAL:

            // Invalid PID/TID specified, or invalid combination of parameters
            return core::PmuError::kInvalidTarget;

        case EMFILE:
        case ENFILE:

            // Too many open file descriptors or PMU hardware counters exhausted.
            return core::PmuError::kTooManyEvents;

        default:
            return core::PmuError::kOpenFailed;
    }
}

auto detectCorePmuTypes(std::string_view event_source_dir) -> std::vector<std::uint32_t>
{
    std::vector<std::uint32_t> types;
    for (auto pmu : kHybridCorePmus)
    {
        if (auto type = readPmuType(std::filesystem::path(event_source_dir) / pmu))
        {
            types.push_back(*type);
        }
    }

    // Non-hybrid CPUs have a single core PMU that generic events already target
    if (types.empty())
    {
        types.push_back(kDefaultPmuType);
    }
    return types;
}

auto corePmuTypesFor(int cpu) -> std::vector<std::uint32_t>
{
    if (cpu >= 0)
    {
        return {kDefaultPmuType};
    }
    return detectCorePmuTypes();
}

}  // namespace threveal::collection
