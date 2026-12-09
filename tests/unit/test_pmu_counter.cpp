/**
 *  @file       test_pmu_counter.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for PmuCounter.
 *
 *  Note: Many PMU operations require CAP_PERFMON or perf_event_paranoid <= 1.
 *  Tests that require privileges will be skipped if permissions are insufficient.
 */

#include "threveal/collection/pmu_counter.hpp"
#include "threveal/core/errors.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <thread>
#include <utility>

#include "pmu_test_support.hpp"

using threveal::collection::PmuCounter;
using threveal::collection::PmuEventType;
using threveal::collection::toString;
using threveal::core::CpuId;
using threveal::core::PmuError;
using threveal::core::TopologyMap;
using threveal::test::burnCycles;
using threveal::test::hasPmuAccess;
using threveal::test::ScopedCpuPin;

namespace
{

/**
 *  Counts cycles while pinned to one CPU and requires a non-zero result.
 */
void requireCyclesCountedOn(CpuId cpu)
{
    ScopedCpuPin pin(cpu);
    REQUIRE(pin.pinned());

    auto counter = PmuCounter::create(PmuEventType::kCycles);
    REQUIRE(counter.has_value());

    REQUIRE(counter->enable().has_value());
    burnCycles();
    REQUIRE(counter->disable().has_value());

    auto value = counter->read();
    REQUIRE(value.has_value());
    REQUIRE(*value > 0);
}

void requireOtherThreadCountedOn(CpuId cpu)
{
    auto counter = PmuCounter::createForCpu(PmuEventType::kCycles, static_cast<int>(cpu));
    if (!counter && counter.error() == PmuError::kPermissionDenied)
    {
        SKIP("Counting a whole CPU needs root or a perf_event_paranoid of 0 or lower");
    }
    REQUIRE(counter.has_value());
    REQUIRE(counter->enable().has_value());

    bool pinned = false;
    std::thread worker(
        [cpu, &pinned]
        {
            ScopedCpuPin pin(cpu);
            pinned = pin.pinned();
            burnCycles();
        });
    worker.join();

    REQUIRE(counter->disable().has_value());
    REQUIRE(pinned);

    auto value = counter->read();
    REQUIRE(value.has_value());
    REQUIRE(*value > 100'000);
}

}  // namespace

TEST_CASE("PmuEventType toString", "[collection][PmuEventType]")
{
    REQUIRE(toString(PmuEventType::kCycles) == "cycles");
    REQUIRE(toString(PmuEventType::kInstructions) == "instructions");
    REQUIRE(toString(PmuEventType::kLlcReferences) == "cache-references");
    REQUIRE(toString(PmuEventType::kLlcMisses) == "cache-misses");
    REQUIRE(toString(PmuEventType::kBranchMisses) == "branch-misses");
}

TEST_CASE("PmuCounter creation requires permissions", "[collection][PmuCounter]")
{
    auto counter = PmuCounter::create(PmuEventType::kCycles);

    if (!hasPmuAccess())
    {
        REQUIRE_FALSE(counter.has_value());
        REQUIRE(counter.error() == PmuError::kPermissionDenied);
    }
    else
    {
        REQUIRE(counter.has_value());
        REQUIRE(counter->isValid());
        REQUIRE(counter->eventType() == PmuEventType::kCycles);
    }
}

TEST_CASE("PmuCounter invalid target", "[collection][PmuCounter]")
{
    auto counter = PmuCounter::create(PmuEventType::kCycles, 999999999);

    REQUIRE_FALSE(counter.has_value());

    REQUIRE((counter.error() == PmuError::kInvalidTarget ||
             counter.error() == PmuError::kPermissionDenied));
}

TEST_CASE("PmuCounter move semantics", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    auto counter1 = PmuCounter::create(PmuEventType::kCycles);
    REQUIRE(counter1.has_value());
    REQUIRE(counter1->isValid());

    int original_fd = counter1->fileDescriptor();

    PmuCounter counter2 = std::move(*counter1);
    REQUIRE(counter2.isValid());
    REQUIRE(counter2.fileDescriptor() == original_fd);
    REQUIRE_FALSE(counter1->isValid());

    auto counter3 = PmuCounter::create(PmuEventType::kInstructions);
    REQUIRE(counter3.has_value());

    counter3 = std::move(counter2);
    REQUIRE(counter3->isValid());
    REQUIRE(counter3->fileDescriptor() == original_fd);
    REQUIRE_FALSE(counter2.isValid());
}

TEST_CASE("PmuCounter enable/disable/reset", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    auto counter = PmuCounter::create(PmuEventType::kCycles);
    REQUIRE(counter.has_value());

    SECTION("enable succeeds")
    {
        auto result = counter->enable();
        REQUIRE(result.has_value());
    }

    SECTION("disable succeeds")
    {
        auto enable_result = counter->enable();
        REQUIRE(enable_result.has_value());

        auto result = counter->disable();
        REQUIRE(result.has_value());
    }

    SECTION("reset succeeds")
    {
        auto result = counter->reset();
        REQUIRE(result.has_value());
    }
}

TEST_CASE("PmuCounter read returns value", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    auto counter = PmuCounter::create(PmuEventType::kCycles);
    REQUIRE(counter.has_value());

    auto enable_result = counter->enable();
    REQUIRE(enable_result.has_value());

    volatile std::uint64_t sum = 0;
    for (std::uint64_t i = 0; i < 100000; ++i)
    {
        sum += i;
    }
    (void)sum;

    auto disable_result = counter->disable();
    REQUIRE(disable_result.has_value());

    auto value = counter->read();
    REQUIRE(value.has_value());
    REQUIRE(*value > 0);
}

TEST_CASE("PmuCounter for a CPU needs a valid CPU", "[collection][PmuCounter]")
{
    auto counter = PmuCounter::createForCpu(PmuEventType::kCycles, -1);

    REQUIRE_FALSE(counter.has_value());
    REQUIRE(counter.error() == PmuError::kInvalidTarget);
}

TEST_CASE("PmuCounter for a CPU counts the threads that run on it", "[collection][PmuCounter]")
{
    auto topology = TopologyMap::loadFromSysfs();
    if (!topology.has_value() || !topology->isHybrid())
    {
        SKIP("Requires a hybrid CPU");
    }

    SECTION("P-core")
    {
        requireOtherThreadCountedOn(topology->getPCores().front());
    }

    SECTION("E-core")
    {
        requireOtherThreadCountedOn(topology->getECores().front());
    }
}

TEST_CASE("PmuCounter counts on both core types of a hybrid CPU", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    auto topology = TopologyMap::loadFromSysfs();
    if (!topology.has_value() || !topology->isHybrid())
    {
        SKIP("Requires a hybrid CPU");
    }

    SECTION("P-core")
    {
        requireCyclesCountedOn(topology->getPCores().front());
    }

    SECTION("E-core")
    {
        requireCyclesCountedOn(topology->getECores().front());
    }
}

TEST_CASE("PmuCounter all event types can be created", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    SECTION("cycles")
    {
        auto counter = PmuCounter::create(PmuEventType::kCycles);
        REQUIRE(counter.has_value());
    }

    SECTION("instructions")
    {
        auto counter = PmuCounter::create(PmuEventType::kInstructions);
        REQUIRE(counter.has_value());
    }

    SECTION("branch misses")
    {
        auto counter = PmuCounter::create(PmuEventType::kBranchMisses);
        REQUIRE(counter.has_value());
    }

    SECTION("LLC references")
    {
        auto counter = PmuCounter::create(PmuEventType::kLlcReferences);

        // LLC events may not be supported on all hardware
        if (!counter.has_value())
        {
            REQUIRE(counter.error() == PmuError::kEventNotSupported);
        }
    }

    SECTION("LLC misses")
    {
        auto counter = PmuCounter::create(PmuEventType::kLlcMisses);

        if (!counter.has_value())
        {
            REQUIRE(counter.error() == PmuError::kEventNotSupported);
        }
    }
}

TEST_CASE("PmuCounter operations on invalid counter fail", "[collection][PmuCounter]")
{
    if (!hasPmuAccess())
    {
        SKIP("PMU access not permitted (perf_event_paranoid > 1)");
    }

    auto counter = PmuCounter::create(PmuEventType::kCycles);
    REQUIRE(counter.has_value());

    PmuCounter moved = std::move(*counter);

    SECTION("read on invalid counter fails")
    {
        auto result = counter->read();
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == PmuError::kInvalidState);
    }

    SECTION("enable on invalid counter fails")
    {
        auto result = counter->enable();
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == PmuError::kInvalidState);
    }

    SECTION("disable on invalid counter fails")
    {
        auto result = counter->disable();
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == PmuError::kInvalidState);
    }

    SECTION("reset on invalid counter fails")
    {
        auto result = counter->reset();
        REQUIRE_FALSE(result.has_value());
        REQUIRE(result.error() == PmuError::kInvalidState);
    }
}
