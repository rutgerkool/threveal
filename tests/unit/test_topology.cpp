/**
 *  @file       test_topology.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for CPU topology detection.
 */

#include "threveal/core/errors.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

using threveal::core::CoreType;
using threveal::core::CpuId;
using threveal::core::formatCpuList;
using threveal::core::parseCoreType;
using threveal::core::parseCpuList;
using threveal::core::TopologyError;
using threveal::core::TopologyMap;

TEST_CASE("parseCpuList parses single numbers", "[topology][parseCpuList]")
{
    SECTION("single digit")
    {
        auto result = parseCpuList("0");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 1);
        REQUIRE((*result)[0] == 0);
    }

    SECTION("multi-digit number")
    {
        auto result = parseCpuList("42");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 1);
        REQUIRE((*result)[0] == 42);
    }

    SECTION("large number")
    {
        auto result = parseCpuList("255");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 1);
        REQUIRE((*result)[0] == 255);
    }
}

TEST_CASE("parseCpuList parses ranges", "[topology][parseCpuList]")
{
    SECTION("simple range")
    {
        auto result = parseCpuList("0-3");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[1] == 1);
        REQUIRE((*result)[2] == 2);
        REQUIRE((*result)[3] == 3);
    }

    SECTION("range starting from non-zero")
    {
        auto result = parseCpuList("12-15");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
        REQUIRE((*result)[0] == 12);
        REQUIRE((*result)[3] == 15);
    }

    SECTION("single element range")
    {
        auto result = parseCpuList("5-5");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 1);
        REQUIRE((*result)[0] == 5);
    }
}

TEST_CASE("parseCpuList parses comma-separated values", "[topology][parseCpuList]")
{
    SECTION("two numbers")
    {
        auto result = parseCpuList("0,2");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 2);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[1] == 2);
    }

    SECTION("multiple numbers")
    {
        auto result = parseCpuList("0,2,4,6");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[1] == 2);
        REQUIRE((*result)[2] == 4);
        REQUIRE((*result)[3] == 6);
    }
}

TEST_CASE("parseCpuList parses mixed format", "[topology][parseCpuList]")
{
    SECTION("range followed by number")
    {
        auto result = parseCpuList("0-3,8");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 5);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[3] == 3);
        REQUIRE((*result)[4] == 8);
    }

    SECTION("number followed by range")
    {
        auto result = parseCpuList("0,4-7");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 5);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[1] == 4);
        REQUIRE((*result)[4] == 7);
    }

    SECTION("typical hybrid CPU format - i7-13700H style")
    {
        auto p_cores = parseCpuList("0-11");
        REQUIRE(p_cores.has_value());
        REQUIRE(p_cores->size() == 12);

        auto e_cores = parseCpuList("12-19");
        REQUIRE(e_cores.has_value());
        REQUIRE(e_cores->size() == 8);
    }

    SECTION("complex mixed format")
    {
        auto result = parseCpuList("0-2,5,8-10,15");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 8);
        REQUIRE((*result)[0] == 0);
        REQUIRE((*result)[2] == 2);
        REQUIRE((*result)[3] == 5);
        REQUIRE((*result)[4] == 8);
        REQUIRE((*result)[7] == 15);
    }
}

TEST_CASE("parseCpuList handles whitespace", "[topology][parseCpuList]")
{
    SECTION("leading whitespace")
    {
        auto result = parseCpuList("  0-3");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
    }

    SECTION("trailing whitespace")
    {
        auto result = parseCpuList("0-3  ");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
    }

    SECTION("trailing newline (typical for sysfs)")
    {
        auto result = parseCpuList("0-3\n");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 4);
    }

    SECTION("whitespace around comma")
    {
        auto result = parseCpuList("0 , 2");
        REQUIRE(result.has_value());
        REQUIRE(result->size() == 2);
    }
}

TEST_CASE("parseCpuList rejects invalid input", "[topology][parseCpuList]")
{
    SECTION("empty string")
    {
        auto result = parseCpuList("");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("whitespace only")
    {
        auto result = parseCpuList("   ");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("inverted range")
    {
        auto result = parseCpuList("5-3");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("non-numeric input")
    {
        auto result = parseCpuList("abc");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("negative number")
    {
        auto result = parseCpuList("-1");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("trailing comma")
    {
        auto result = parseCpuList("0,1,");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }
}

TEST_CASE("formatCpuList writes single CPUs and ranges", "[topology][formatCpuList]")
{
    SECTION("no CPUs")
    {
        REQUIRE(formatCpuList({}).empty());
    }

    SECTION("single CPU")
    {
        std::vector<CpuId> cpus = {5};
        REQUIRE(formatCpuList(cpus) == "5");
    }

    SECTION("two consecutive CPUs as a range")
    {
        std::vector<CpuId> cpus = {0, 1};
        REQUIRE(formatCpuList(cpus) == "0-1");
    }

    SECTION("separate CPUs")
    {
        std::vector<CpuId> cpus = {1, 3, 5};
        REQUIRE(formatCpuList(cpus) == "1,3,5");
    }

    SECTION("ranges and single CPUs mixed")
    {
        std::vector<CpuId> cpus = {0, 1, 2, 12, 13, 19};
        REQUIRE(formatCpuList(cpus) == "0-2,12-13,19");
    }
}

TEST_CASE("formatCpuList ignores order and duplicates", "[topology][formatCpuList]")
{
    std::vector<CpuId> cpus = {14, 3, 0, 2, 1, 3, 0};
    REQUIRE(formatCpuList(cpus) == "0-3,14");
}

TEST_CASE("formatCpuList round-trips through parseCpuList", "[topology][formatCpuList]")
{
    for (const std::string list : {"0", "0-11", "12-19", "0-3,14", "1,3,5", "0-2,12-13,19"})
    {
        auto cpus = parseCpuList(list);
        REQUIRE(cpus.has_value());
        REQUIRE(formatCpuList(*cpus) == list);
    }
}

TEST_CASE("TopologyMap construction and basic queries", "[topology][TopologyMap]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3, 4, 5};
    std::vector<CpuId> e_cores = {6, 7, 8, 9};

    TopologyMap map(p_cores, e_cores);

    SECTION("totalCpuCount returns sum of both core types")
    {
        REQUIRE(map.totalCpuCount() == 10);
    }

    SECTION("isHybrid returns true when both core types present")
    {
        REQUIRE(map.isHybrid() == true);
    }

    SECTION("getPCores returns correct span")
    {
        auto result = map.getPCores();
        REQUIRE(result.size() == 6);
        REQUIRE(result[0] == 0);
        REQUIRE(result[5] == 5);
    }

    SECTION("getECores returns correct span")
    {
        auto result = map.getECores();
        REQUIRE(result.size() == 4);
        REQUIRE(result[0] == 6);
        REQUIRE(result[3] == 9);
    }
}

TEST_CASE("TopologyMap getCoreType classification", "[topology][TopologyMap]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3};
    std::vector<CpuId> e_cores = {8, 9, 10, 11};

    TopologyMap map(p_cores, e_cores);

    SECTION("P-cores are correctly identified")
    {
        for (CpuId cpu : p_cores)
        {
            auto result = map.getCoreType(cpu);
            REQUIRE(result.has_value());
            REQUIRE(*result == CoreType::kPCore);
        }
    }

    SECTION("E-cores are correctly identified")
    {
        for (CpuId cpu : e_cores)
        {
            auto result = map.getCoreType(cpu);
            REQUIRE(result.has_value());
            REQUIRE(*result == CoreType::kECore);
        }
    }

    SECTION("gap CPUs return error")
    {
        auto result = map.getCoreType(5);
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kInvalidCpuId);
    }

    SECTION("out of range CPU returns error")
    {
        auto result = map.getCoreType(99);
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kInvalidCpuId);
    }
}

TEST_CASE("TopologyMap handles non-hybrid configurations", "[topology][TopologyMap]")
{
    SECTION("P-cores only")
    {
        std::vector<CpuId> p_cores = {0, 1, 2, 3};
        std::vector<CpuId> e_cores = {};

        TopologyMap map(p_cores, e_cores);

        REQUIRE(map.isHybrid() == false);
        REQUIRE(map.totalCpuCount() == 4);
        REQUIRE(map.getPCores().size() == 4);
        REQUIRE(map.getECores().empty());
    }

    SECTION("E-cores only")
    {
        std::vector<CpuId> p_cores = {};
        std::vector<CpuId> e_cores = {0, 1, 2, 3};

        TopologyMap map(p_cores, e_cores);

        REQUIRE(map.isHybrid() == false);
        REQUIRE(map.totalCpuCount() == 4);
        REQUIRE(map.getPCores().empty());
        REQUIRE(map.getECores().size() == 4);
    }

    SECTION("empty topology")
    {
        std::vector<CpuId> p_cores = {};
        std::vector<CpuId> e_cores = {};

        TopologyMap map(p_cores, e_cores);

        REQUIRE(map.isHybrid() == false);
        REQUIRE(map.totalCpuCount() == 0);
    }
}

TEST_CASE("TopologyMap handles realistic i7-13700H topology", "[topology][TopologyMap]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    std::vector<CpuId> e_cores = {12, 13, 14, 15, 16, 17, 18, 19};

    TopologyMap map(p_cores, e_cores);

    REQUIRE(map.isHybrid() == true);
    REQUIRE(map.totalCpuCount() == 20);

    for (CpuId cpu = 0; cpu <= 11; ++cpu)
    {
        auto result = map.getCoreType(cpu);
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kPCore);
    }

    for (CpuId cpu = 12; cpu <= 19; ++cpu)
    {
        auto result = map.getCoreType(cpu);
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kECore);
    }
}

TEST_CASE("parseCoreType parses P-core identifiers", "[topology][parseCoreType]")
{
    SECTION("modern kernel format")
    {
        auto result = parseCoreType("Core");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kPCore);
    }

    SECTION("older kernel format")
    {
        auto result = parseCoreType("intel_core");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kPCore);
    }

    SECTION("with trailing newline")
    {
        auto result = parseCoreType("Core\n");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kPCore);
    }

    SECTION("with surrounding whitespace")
    {
        auto result = parseCoreType("  Core  ");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kPCore);
    }
}

TEST_CASE("parseCoreType parses E-core identifiers", "[topology][parseCoreType]")
{
    SECTION("modern kernel format")
    {
        auto result = parseCoreType("Atom");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kECore);
    }

    SECTION("older kernel format")
    {
        auto result = parseCoreType("intel_atom");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kECore);
    }

    SECTION("with trailing newline")
    {
        auto result = parseCoreType("Atom\n");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kECore);
    }

    SECTION("with surrounding whitespace")
    {
        auto result = parseCoreType("  Atom  ");
        REQUIRE(result.has_value());
        REQUIRE(*result == CoreType::kECore);
    }
}

TEST_CASE("parseCoreType rejects invalid input", "[topology][parseCoreType]")
{
    SECTION("empty string")
    {
        auto result = parseCoreType("");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("whitespace only")
    {
        auto result = parseCoreType("   ");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("unknown core type")
    {
        auto result = parseCoreType("Unknown");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("case sensitive - lowercase")
    {
        auto result = parseCoreType("core");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("case sensitive - uppercase")
    {
        auto result = parseCoreType("ATOM");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }

    SECTION("numeric input")
    {
        auto result = parseCoreType("0");
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == TopologyError::kParseError);
    }
}

TEST_CASE("TopologyMap isSmtSibling without SMT data", "[topology][TopologyMap][smt]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3};
    std::vector<CpuId> e_cores = {4, 5, 6, 7};

    TopologyMap map(p_cores, e_cores);

    SECTION("returns false when SMT data unavailable")
    {
        REQUIRE(map.isSmtSibling(0, 1) == false);
        REQUIRE(map.isSmtSibling(0, 2) == false);
        REQUIRE(map.isSmtSibling(4, 5) == false);
    }

    SECTION("returns false for same CPU")
    {
        REQUIRE(map.isSmtSibling(0, 0) == false);
        REQUIRE(map.isSmtSibling(4, 4) == false);
    }

    SECTION("returns false for out of range CPUs")
    {
        REQUIRE(map.isSmtSibling(0, 99) == false);
        REQUIRE(map.isSmtSibling(99, 0) == false);
        REQUIRE(map.isSmtSibling(99, 100) == false);
    }
}

TEST_CASE("TopologyMap isSmtSibling with physical core IDs", "[topology][TopologyMap][smt]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    std::vector<CpuId> e_cores = {12, 13, 14, 15, 16, 17, 18, 19};
    std::vector<CpuId> core_ids = {0,  0,  4,  4,  8,  8,  12, 12, 16, 16,
                                   20, 20, 24, 25, 26, 27, 28, 29, 30, 31};

    TopologyMap map(p_cores, e_cores, core_ids);

    SECTION("CPUs on the same P-core are siblings")
    {
        REQUIRE(map.isSmtSibling(0, 1));
        REQUIRE(map.isSmtSibling(1, 0));
        REQUIRE(map.isSmtSibling(10, 11));
    }

    SECTION("CPUs on different cores are not siblings")
    {
        REQUIRE_FALSE(map.isSmtSibling(1, 2));
        REQUIRE_FALSE(map.isSmtSibling(11, 12));
        REQUIRE_FALSE(map.isSmtSibling(12, 13));
    }

    SECTION("a CPU is not its own sibling")
    {
        REQUIRE_FALSE(map.isSmtSibling(0, 0));
    }

    SECTION("CPUs with unknown cores are not siblings")
    {
        core_ids[0] = threveal::core::kInvalidCpuId;
        core_ids[1] = threveal::core::kInvalidCpuId;
        TopologyMap partial(p_cores, e_cores, core_ids);

        REQUIRE_FALSE(partial.isSmtSibling(0, 1));
    }
}

TEST_CASE("TopologyMap finds the SMT sibling of a CPU", "[topology][TopologyMap][smt]")
{
    std::vector<CpuId> p_cores = {0, 1, 2, 3};
    std::vector<CpuId> e_cores = {4, 5};
    std::vector<CpuId> core_ids = {0, 0, 4, 4, 8, 9};
    TopologyMap map(p_cores, e_cores, core_ids);

    REQUIRE(map.smtSiblingOf(0) == 1);
    REQUIRE(map.smtSiblingOf(3) == 2);
    REQUIRE_FALSE(map.smtSiblingOf(4).has_value());
    REQUIRE_FALSE(map.smtSiblingOf(6).has_value());
    REQUIRE_FALSE(TopologyMap(p_cores, e_cores).smtSiblingOf(0).has_value());
}

TEST_CASE("TopologyMap returns the physical core IDs it was given", "[topology][TopologyMap][smt]")
{
    std::vector<CpuId> p_cores = {0, 1};
    std::vector<CpuId> e_cores = {2};
    std::vector<CpuId> core_ids = {0, 0, 8};

    REQUIRE(TopologyMap(p_cores, e_cores, core_ids).getPhysicalCoreIds().size() == 3);
    REQUIRE(TopologyMap(p_cores, e_cores, core_ids).getPhysicalCoreIds()[2] == 8);
    REQUIRE(TopologyMap(p_cores, e_cores).getPhysicalCoreIds().empty());
}
