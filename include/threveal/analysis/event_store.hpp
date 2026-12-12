/**
 *  @file       event_store.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Storage and querying of migration and PMU events.
 */

#ifndef THREVEAL_ANALYSIS_EVENT_STORE_HPP_
#define THREVEAL_ANALYSIS_EVENT_STORE_HPP_

#include "threveal/core/events.hpp"
#include "threveal/core/types.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace threveal::analysis
{

/**
 *  Stores migration events and PMU samples for analysis.
 */
class EventStore
{
  public:
    /**
     *  Constructs an empty EventStore.
     */
    EventStore() = default;

    /**
     *  Adds a migration event to the store.
     *
     *  @param      event  The migration event to store.
     */
    void addMigration(core::MigrationEvent event);

    /**
     *  Adds a PMU sample to the store.
     *
     *  @param      sample  The PMU sample to store.
     */
    void addPmuSample(core::PmuSample sample);

    /**
     *  Adds a CPU sample to the store.
     *
     *  @param      sample  The CPU sample to store.
     */
    void addCpuSample(core::CpuSample sample);

    /**
     *  Returns a view of all stored migration events.
     *
     *  @return     A span of all migration events in insertion order.
     */
    [[nodiscard]] auto allMigrations() const noexcept -> std::span<const core::MigrationEvent>;

    /**
     *  Returns a view of all stored PMU samples.
     *
     *  @return     A span of all PMU samples in insertion order.
     */
    [[nodiscard]] auto allPmuSamples() const noexcept -> std::span<const core::PmuSample>;

    /**
     *  Returns a view of all stored CPU samples.
     *
     *  @return     A span of all CPU samples, sorted by timestamp.
     */
    [[nodiscard]] auto allCpuSamples() const noexcept -> std::span<const core::CpuSample>;

    /**
     *  Returns all migrations for a specific thread.
     *
     *  @param      tid  The thread ID to filter by.
     *  @return     A vector of migrations for the specified thread.
     */
    [[nodiscard]] auto migrationsForThread(std::uint32_t tid) const
        -> std::vector<core::MigrationEvent>;

    /**
     *  Returns all migrations within a time range.
     *
     *  @param      start_ns  Start of time range, nanoseconds since boot.
     *  @param      end_ns    End of time range, nanoseconds since boot.
     *  @return     A vector of migrations within the specified range.
     */
    [[nodiscard]] auto migrationsInRange(std::uint64_t start_ns, std::uint64_t end_ns) const
        -> std::vector<core::MigrationEvent>;

    /**
     *  Returns all PMU samples for a specific thread.
     *
     *  @param      tid  The thread ID to filter by.
     *  @return     A vector of PMU samples for the specified thread.
     */
    [[nodiscard]] auto pmuSamplesForThread(std::uint32_t tid) const -> std::vector<core::PmuSample>;

    /**
     *  Finds the PMU sample closest to and before a migration event.
     *
     *  @param      migration  The migration event to correlate.
     *  @return     The closest PMU sample before the migration, or std::nullopt
     *              if no suitable sample exists.
     */
    [[nodiscard]] auto pmuBeforeMigration(const core::MigrationEvent& migration) const
        -> std::optional<core::PmuSample>;

    /**
     *  Finds the PMU sample closest to and after a migration event.
     *
     *  @param      migration  The migration event to correlate.
     *  @return     The closest PMU sample after the migration, or std::nullopt
     *              if no suitable sample exists.
     */
    [[nodiscard]] auto pmuAfterMigration(const core::MigrationEvent& migration) const
        -> std::optional<core::PmuSample>;

    /**
     *  Returns the number of stored migration events.
     *
     *  @return     The count of migration events.
     */
    [[nodiscard]] auto migrationCount() const noexcept -> std::size_t;

    /**
     *  Returns the number of stored PMU samples.
     *
     *  @return     The count of PMU samples.
     */
    [[nodiscard]] auto pmuSampleCount() const noexcept -> std::size_t;

    /**
     *  Removes all stored events.
     */
    void clear() noexcept;

  private:
    std::vector<core::MigrationEvent> migrations_;
    std::vector<core::PmuSample> pmu_samples_;
    std::vector<core::CpuSample> cpu_samples_;
};

}  // namespace threveal::analysis

#endif  // THREVEAL_ANALYSIS_EVENT_STORE_HPP_
