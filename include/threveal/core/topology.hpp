/**
 *  @file       topology.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  CPU topology detection for Intel hybrid architectures.
 */

#ifndef THREVEAL_CORE_TOPOLOGY_HPP_
#define THREVEAL_CORE_TOPOLOGY_HPP_

#include "threveal/core/errors.hpp"
#include "threveal/core/types.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace threveal::core
{

/**
 *  Maps logical CPU IDs to their core type classification.
 */
class TopologyMap
{
  public:
    /**
     *  Constructs an empty TopologyMap.
     */
    TopologyMap() = default;

    /**
     *  Constructs a TopologyMap from known P-core and E-core CPU lists.
     *
     *  @param      p_cores  Span of CPU IDs that are Performance cores.
     *  @param      e_cores  Span of CPU IDs that are Efficiency cores.
     */
    TopologyMap(std::span<const CpuId> p_cores, std::span<const CpuId> e_cores);

    /**
     *  Constructs a TopologyMap from known core lists and the physical core of each CPU.
     *
     *  @param      p_cores            Span of CPU IDs that are Performance cores.
     *  @param      e_cores            Span of CPU IDs that are Efficiency cores.
     *  @param      physical_core_ids  The physical core of each CPU, indexed by CPU ID, with
     *                                 kInvalidCpuId where it is unknown.
     */
    TopologyMap(std::span<const CpuId> p_cores, std::span<const CpuId> e_cores,
                std::span<const CpuId> physical_core_ids);

    /**
     *  Retrieves the core type for a given CPU ID.
     *
     *  @param      cpu_id  The logical CPU identifier
     *  @return     The core type on success, or TopologyError::kInvalidCpuId
     *              if the CPU ID is out of range.
     */
    [[nodiscard]] auto getCoreType(CpuId cpu_id) const -> std::expected<CoreType, TopologyError>;

    /**
     *  Returns a view of all P-core CPU IDs.
     *
     *  @return     A span containing all Performance core CPU IDs.
     */
    [[nodiscard]] auto getPCores() const noexcept -> std::span<const CpuId>;

    /**
     *  Returns a view of all E-core CPU IDs.
     *
     *  @return     A span containing all Efficiency core CPU IDs.
     */
    [[nodiscard]] auto getECores() const noexcept -> std::span<const CpuId>;

    /**
     *  Returns the total number of CPUs in the topology.
     *
     *  @return     The count of all CPUs
     */
    [[nodiscard]] auto totalCpuCount() const noexcept -> std::size_t;

    /**
     *  Checks if the topology represents a hybrid CPU.
     *
     *  @return     True if both P-cores and E-cores are present.
     */
    [[nodiscard]] auto isHybrid() const noexcept -> bool;

    /**
     *  Checks if two CPUs are SMT (hyperthreading) siblings.
     *
     *  @param      cpu_a  First logical CPU identifier.
     *  @param      cpu_b  Second logical CPU identifier.
     *  @return     True if both CPUs share the same physical core.
     *              Returns false if SMT data is unavailable or CPUs are invalid.
     */
    [[nodiscard]] auto isSmtSibling(CpuId cpu_a, CpuId cpu_b) const noexcept -> bool;

    /**
     *  Finds the SMT (hyperthreading) sibling of a CPU.
     *
     *  @param      cpu_id  The logical CPU identifier.
     *  @return     The other logical CPU on the same physical core
     */
    [[nodiscard]] auto smtSiblingOf(CpuId cpu_id) const noexcept -> std::optional<CpuId>;

    /**
     *  Retrieves the physical core of each CPU.
     *
     *  @return     The physical core IDs indexed by CPU ID, or an empty span if they are
     *              unknown.
     */
    [[nodiscard]] auto getPhysicalCoreIds() const noexcept -> std::span<const CpuId>;

    /**
     *  Loads CPU topology from sysfs.
     *
     *  @return     A populated TopologyMap on success, or a TopologyError
     *              indicating why detection failed.
     */
    [[nodiscard]] static auto loadFromSysfs() -> std::expected<TopologyMap, TopologyError>;

  private:
    /**
     *  Builds the CPU ID to CoreType lookup table.
     */
    void buildLookupTable();

    /**
     *  Loads SMT sibling data from sysfs.
     */
    void loadSmtData();

    std::vector<CpuId> p_cores_;
    std::vector<CpuId> e_cores_;
    std::vector<CoreType> cpu_to_type_;
    std::vector<CpuId> physical_core_id_;
};

/**
 *  Parses a CPU list string in sysfs format.
 *
 *  @param      content  The CPU list string to parse
 *  @return     A vector of CPU IDs on success, or TopologyError::kParseError
 *              if the format is invalid.
 */
[[nodiscard]] auto parseCpuList(std::string_view content)
    -> std::expected<std::vector<CpuId>, TopologyError>;

/**
 *  Formats CPU IDs as a CPU list string in sysfs format, like "0-11,14"
 *
 *  @param      cpus  The CPU IDs to format, in any order and possibly repeated
 *  @return     The CPU list with runs of consecutive IDs written as ranges, or an
 *              empty string if there are no CPUs
 */
[[nodiscard]] auto formatCpuList(std::span<const CpuId> cpus) -> std::string;

/**
 *  Parses a core_type sysfs string to determine the core type.
 *
 *  @param      content  The core_type string to parse
 *  @return     The CoreType on success, or TopologyError::kParseError
 *              if the format is not recognized.
 */
[[nodiscard]] auto parseCoreType(std::string_view content)
    -> std::expected<CoreType, TopologyError>;

}  // namespace threveal::core

#endif  // THREVEAL_CORE_TOPOLOGY_HPP_
