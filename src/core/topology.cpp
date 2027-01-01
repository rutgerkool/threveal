/**
 *  @file       topology.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of CPU topology detection.
 */

#include "threveal/core/topology.hpp"

#include "threveal/core/errors.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace threveal::core
{

namespace
{

/**
 *  Trims leading and trailing whitespace from a string view.
 *
 *  @param      str  The string view to trim.
 *  @return     A string view with whitespace removed from both ends.
 */
[[nodiscard]] constexpr auto trim(std::string_view str) noexcept -> std::string_view
{
    const char* whitespace = " \t\n\r";

    // Find first non-whitespace character
    auto start = str.find_first_not_of(whitespace);
    if (start == std::string_view::npos)
    {
        // String is all whitespace
        return {};
    }

    // Find last non-whitespace character
    auto end = str.find_last_not_of(whitespace);

    return str.substr(start, end - start + 1);
}

/**
 *  Parses a single unsigned integer from a string view.
 *
 *  @param      str  The string containing the number to parse.
 *  @return     The parsed CpuId on success, or TopologyError::kParseError
 *              if the string is not a valid unsigned integer.
 */
[[nodiscard]] auto parseNumber(std::string_view str) -> std::expected<CpuId, TopologyError>
{
    str = trim(str);

    if (str.empty())
    {
        return std::unexpected(TopologyError::kParseError);
    }

    CpuId value{};

    // ptr points to first unconsumed char, ec holds any error code
    auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), value);

    // Fail if parsing error or if input wasn't fully consumed
    if (ec != std::errc{} || ptr != str.data() + str.size())
    {
        return std::unexpected(TopologyError::kParseError);
    }

    return value;
}

/**
 *  Parses a single element which may be a number or a range.
 *
 *  @param      element  The element string to parse.
 *  @param      result   Vector to append parsed CPU IDs to.
 *  @return     Success or TopologyError::kParseError if format is invalid.
 */
[[nodiscard]] auto parseElement(std::string_view element, std::vector<CpuId>& result)
    -> std::expected<void, TopologyError>
{
    element = trim(element);

    if (element.empty())
    {
        return std::unexpected(TopologyError::kParseError);
    }

    // Check if element contains a dash (indicating a range)
    auto dash_pos = element.find('-');

    // Single number: parse and append, propagating any error via transform
    if (dash_pos == std::string_view::npos)
    {
        return parseNumber(element).transform(
            [&result](CpuId num)
            {
                result.push_back(num);
            });
    }

    // Range: split on dash and parse both ends
    auto start_str = element.substr(0, dash_pos);
    auto end_str = element.substr(dash_pos + 1);

    auto start = parseNumber(start_str);
    if (!start)
    {
        return std::unexpected(start.error());
    }

    auto end = parseNumber(end_str);
    if (!end)
    {
        return std::unexpected(end.error());
    }

    // Reject invalid ranges
    if (*start > *end)
    {
        return std::unexpected(TopologyError::kParseError);
    }

    // Expand range into individual CPU IDs
    for (CpuId cpu = *start; cpu <= *end; ++cpu)
    {
        result.push_back(cpu);
    }

    return {};
}

// Sysfs paths for Intel hybrid CPU topology detection
constexpr std::string_view kPCoreSysfsPath = "/sys/devices/cpu_core/cpus";
constexpr std::string_view kECoreSysfsPath = "/sys/devices/cpu_atom/cpus";
constexpr std::string_view kCpuBasePath = "/sys/devices/system/cpu";

/**
 *  Reads the entire contents of a file into a string.
 *
 *  @param      path  The filesystem path to read.
 *  @return     The file contents on success, or TopologyError indicating
 *              why the read failed.
 */
[[nodiscard]] auto readFileContents(std::string_view path)
    -> std::expected<std::string, TopologyError>
{
    std::ifstream file{std::string(path)};

    if (!file.is_open())
    {
        // Could be permission denied or file not found
        return std::unexpected(TopologyError::kSysfsNotFound);
    }

    std::string content;
    if (!std::getline(file, content))
    {
        // File exists but is empty or unreadable
        return std::unexpected(TopologyError::kParseError);
    }

    return content;
}

/**
 *  Loads topology using per-CPU core_type files
 *
 *  @return     A populated TopologyMap on success, or TopologyError
 *              indicating why detection failed.
 */
[[nodiscard]] auto loadFromCoreType() -> std::expected<TopologyMap, TopologyError>
{
    namespace fs = std::filesystem;

    std::vector<CpuId> p_cores;
    std::vector<CpuId> e_cores;

    std::error_code ec;
    auto dir_iter = fs::directory_iterator(kCpuBasePath, ec);
    if (ec)
    {
        return std::unexpected(TopologyError::kSysfsNotFound);
    }

    for (const auto& entry : dir_iter)
    {
        if (!entry.is_directory(ec) || ec)
        {
            continue;
        }

        // Check for cpu[0-9]+ pattern
        auto filename = entry.path().filename().string();
        if (filename.size() < 4 || filename.substr(0, 3) != "cpu")
        {
            continue;
        }

        // Parse the CPU ID from directory name
        auto cpu_id_str = std::string_view(filename).substr(3);
        auto cpu_id = parseNumber(cpu_id_str);
        if (!cpu_id)
        {
            // Not a numeric CPU directory
            continue;
        }

        // Read this CPU's core_type file
        auto core_type_path = entry.path() / "topology" / "core_type";
        auto core_type_content = readFileContents(core_type_path.string());
        if (!core_type_content)
        {
            continue;
        }

        auto core_type = parseCoreType(*core_type_content);
        if (!core_type)
        {
            continue;
        }

        if (*core_type == CoreType::kPCore)
        {
            p_cores.push_back(*cpu_id);
        }
        else if (*core_type == CoreType::kECore)
        {
            e_cores.push_back(*cpu_id);
        }
    }

    if (p_cores.empty() && e_cores.empty())
    {
        return std::unexpected(TopologyError::kSysfsNotFound);
    }

    // Validate hybrid configuration
    if (p_cores.empty() || e_cores.empty())
    {
        return std::unexpected(TopologyError::kNotHybridCpu);
    }

    std::ranges::sort(p_cores);
    std::ranges::sort(e_cores);

    return TopologyMap{p_cores, e_cores};
}

}  // namespace

TopologyMap::TopologyMap(std::span<const CpuId> p_cores, std::span<const CpuId> e_cores)
    : p_cores_(p_cores.begin(), p_cores.end()), e_cores_(e_cores.begin(), e_cores.end())
{
    buildLookupTable();
}

TopologyMap::TopologyMap(std::span<const CpuId> p_cores, std::span<const CpuId> e_cores,
                         std::span<const CpuId> physical_core_ids)
    : TopologyMap(p_cores, e_cores)
{
    physical_core_id_.assign(physical_core_ids.begin(), physical_core_ids.end());
}

auto TopologyMap::getCoreType(CpuId cpu_id) const -> std::expected<CoreType, TopologyError>
{
    if (cpu_id >= cpu_to_type_.size())
    {
        return std::unexpected(TopologyError::kInvalidCpuId);
    }

    auto type = cpu_to_type_[cpu_id];

    if (type == CoreType::kUnknown)
    {
        return std::unexpected(TopologyError::kInvalidCpuId);
    }

    return type;
}

auto TopologyMap::getPCores() const noexcept -> std::span<const CpuId>
{
    return p_cores_;
}

auto TopologyMap::getECores() const noexcept -> std::span<const CpuId>
{
    return e_cores_;
}

auto TopologyMap::totalCpuCount() const noexcept -> std::size_t
{
    return p_cores_.size() + e_cores_.size();
}

auto TopologyMap::isHybrid() const noexcept -> bool
{
    return !p_cores_.empty() && !e_cores_.empty();
}

auto TopologyMap::isSmtSibling(CpuId cpu_a, CpuId cpu_b) const noexcept -> bool
{
    // Can't be siblings if SMT data unavailable
    if (physical_core_id_.empty())
    {
        return false;
    }

    if (cpu_a >= physical_core_id_.size() || cpu_b >= physical_core_id_.size())
    {
        return false;
    }

    // Check for invalid/unknown physical core IDs
    if (physical_core_id_[cpu_a] == kInvalidCpuId || physical_core_id_[cpu_b] == kInvalidCpuId)
    {
        return false;
    }

    // SMT siblings share the same physical core but are different logical CPUs
    return cpu_a != cpu_b && physical_core_id_[cpu_a] == physical_core_id_[cpu_b];
}

auto TopologyMap::smtSiblingOf(CpuId cpu_id) const noexcept -> std::optional<CpuId>
{
    for (CpuId other = 0; other < physical_core_id_.size(); ++other)
    {
        if (isSmtSibling(cpu_id, other))
        {
            return other;
        }
    }

    return std::nullopt;
}

auto TopologyMap::getPhysicalCoreIds() const noexcept -> std::span<const CpuId>
{
    return physical_core_id_;
}

auto TopologyMap::loadFromSysfs() -> std::expected<TopologyMap, TopologyError>
{
    // Primary method: use cpu_core/cpu_atom sysfs entries
    auto p_core_content = readFileContents(kPCoreSysfsPath);
    if (p_core_content)
    {
        // P-cores sysfs exists, continue with primary method
        auto p_cores = parseCpuList(*p_core_content);
        if (!p_cores)
        {
            return std::unexpected(p_cores.error());
        }

        auto e_core_content = readFileContents(kECoreSysfsPath);
        if (!e_core_content)
        {
            // P-cores exist but E-cores don't
            return std::unexpected(TopologyError::kNotHybridCpu);
        }

        auto e_cores = parseCpuList(*e_core_content);
        if (!e_cores)
        {
            return std::unexpected(e_cores.error());
        }

        TopologyMap map{*p_cores, *e_cores};
        map.loadSmtData();
        return map;
    }

    // Fallback: use per-CPU core_type files
    auto fallback_result = loadFromCoreType();
    if (fallback_result)
    {
        fallback_result->loadSmtData();
    }

    return fallback_result;
}

void TopologyMap::buildLookupTable()
{
    // Find the maximum CPU ID to size the lookup table
    CpuId max_cpu = 0;

    for (CpuId cpu : p_cores_)
    {
        max_cpu = std::max(max_cpu, cpu);
    }

    for (CpuId cpu : e_cores_)
    {
        max_cpu = std::max(max_cpu, cpu);
    }

    cpu_to_type_.resize(max_cpu + 1, CoreType::kUnknown);

    for (CpuId cpu : p_cores_)
    {
        cpu_to_type_[cpu] = CoreType::kPCore;
    }

    for (CpuId cpu : e_cores_)
    {
        cpu_to_type_[cpu] = CoreType::kECore;
    }
}

void TopologyMap::loadSmtData()
{
    namespace fs = std::filesystem;

    // Find max CPU ID to size the vector
    CpuId max_cpu = 0;
    for (CpuId cpu : p_cores_)
    {
        max_cpu = std::max(max_cpu, cpu);
    }

    for (CpuId cpu : e_cores_)
    {
        max_cpu = std::max(max_cpu, cpu);
    }

    // Initialize with invalid values
    physical_core_id_.resize(max_cpu + 1, kInvalidCpuId);

    // Read physical core ID for each CPU
    for (CpuId cpu = 0; cpu <= max_cpu; ++cpu)
    {
        auto path = fs::path(kCpuBasePath) / ("cpu" + std::to_string(cpu)) / "topology" / "core_id";
        auto content = readFileContents(path.string());
        if (!content)
        {
            continue;
        }

        auto core_id = parseNumber(trim(*content));
        if (!core_id)
        {
            continue;
        }

        physical_core_id_[cpu] = *core_id;
    }
}

auto parseCpuList(std::string_view content) -> std::expected<std::vector<CpuId>, TopologyError>
{
    content = trim(content);

    if (content.empty())
    {
        return std::unexpected(TopologyError::kParseError);
    }

    std::vector<CpuId> result;
    std::size_t pos = 0;

    // Iterate through comma-separated elements
    while (pos < content.size())
    {
        auto comma_pos = content.find(',', pos);
        auto element = (comma_pos == std::string_view::npos) ? content.substr(pos)
                                                             : content.substr(pos, comma_pos - pos);

        if (auto parse_result = parseElement(element, result); !parse_result)
        {
            return std::unexpected(parse_result.error());
        }

        // No more commas means we've processed the last element
        if (comma_pos == std::string_view::npos)
        {
            break;
        }

        pos = comma_pos + 1;

        if (pos >= content.size())
        {
            return std::unexpected(TopologyError::kParseError);
        }
    }

    return result;
}

auto formatCpuList(std::span<const CpuId> cpus) -> std::string
{
    std::vector<CpuId> sorted(cpus.begin(), cpus.end());
    std::ranges::sort(sorted);
    auto duplicates = std::ranges::unique(sorted);
    sorted.erase(duplicates.begin(), duplicates.end());

    std::string result;
    for (std::size_t first = 0; first < sorted.size();)
    {
        auto last = first;
        while (last + 1 < sorted.size() && sorted[last + 1] == sorted[last] + 1)
        {
            ++last;
        }

        if (!result.empty())
        {
            result += ',';
        }

        result += std::to_string(sorted[first]);
        if (last > first)
        {
            result += '-';
            result += std::to_string(sorted[last]);
        }

        first = last + 1;
    }

    return result;
}

auto parseCoreType(std::string_view content) -> std::expected<CoreType, TopologyError>
{
    auto trimmed = trim(content);

    if (trimmed == "Core" || trimmed == "intel_core")
    {
        return CoreType::kPCore;
    }

    if (trimmed == "Atom" || trimmed == "intel_atom")
    {
        return CoreType::kECore;
    }

    return std::unexpected(TopologyError::kParseError);
}

}  // namespace threveal::core
