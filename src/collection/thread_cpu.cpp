/**
 *  @file       thread_cpu.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of the thread CPU lookup.
 */

#include "threveal/collection/thread_cpu.hpp"

#include "threveal/core/types.hpp"

#include <cerrno>
#include <charconv>
#include <cstddef>
#include <expected>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <sched.h>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <system_error>
#include <vector>

namespace threveal::collection
{

namespace
{

/**
 *  Position of the processor field among the fields after the comm field.
 *
 *  The processor is field 39 of the stat line and the first field after comm is field 3.
 */
constexpr std::ptrdiff_t kProcessorFieldIndex = 39 - 3;

}  // namespace

auto parseLastCpu(std::string_view stat_line) -> std::optional<core::CpuId>
{
    // The comm field may contain spaces and parentheses, so count from its closing one
    auto comm_end = stat_line.rfind(')');
    if (comm_end == std::string_view::npos)
    {
        return std::nullopt;
    }

    // Dropping the first field skips the empty token before the space after ')'
    auto fields = stat_line.substr(comm_end + 1) | std::views::split(' ') | std::views::drop(1);
    auto field_it = std::ranges::next(fields.begin(), kProcessorFieldIndex, fields.end());
    if (field_it == fields.end())
    {
        return std::nullopt;
    }

    std::string_view field((*field_it).begin(), (*field_it).end());
    core::CpuId cpu = 0;
    auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), cpu);
    if (error != std::errc{} || end != field.data() + field.size())
    {
        return std::nullopt;
    }

    return cpu;
}

auto readLastCpu(pid_t tid) -> std::optional<core::CpuId>
{
    std::ifstream file("/proc/" + std::to_string(tid) + "/stat");
    std::string line;
    if (!std::getline(file, line))
    {
        return std::nullopt;
    }

    return parseLastCpu(line);
}

auto readAllowedCpus(pid_t tid) -> std::expected<std::vector<core::CpuId>, std::error_code>
{
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    if (sched_getaffinity(tid, sizeof(allowed), &allowed) != 0)
    {
        return std::unexpected(std::error_code(errno, std::system_category()));
    }

    constexpr std::size_t kMaxCpus = CPU_SETSIZE;

    std::vector<core::CpuId> cpus;
    for (std::size_t cpu = 0; cpu < kMaxCpus; ++cpu)
    {
        if (CPU_ISSET(cpu, &allowed))
        {
            cpus.push_back(static_cast<core::CpuId>(cpu));
        }
    }

    return cpus;
}

}  // namespace threveal::collection
