/**
 *  @file       recording.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  JSON serialization of recordings.
 */

#include "threveal/storage/recording.hpp"

#include "threveal/analysis/event_store.hpp"
#include "threveal/core/events.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace threveal::storage
{

namespace
{

using nlohmann::json;

constexpr std::string_view kFormatName = "threveal-recording";

/**
 *  Reads an unsigned integer field, rejecting negative, fractional and out-of-range values.
 */
template <typename T>
auto unsignedField(const json& value, const char* key) -> T
{
    const auto& field = value.at(key);
    if (!field.is_number_unsigned() || field.get<std::uint64_t>() > std::numeric_limits<T>::max())
    {
        throw std::out_of_range(key);
    }

    return static_cast<T>(field.get<std::uint64_t>());
}

/**
 *  Reads a list of CPU IDs with the same checks as unsignedField().
 */
auto cpuList(const json& value, const char* key) -> std::vector<core::CpuId>
{
    std::vector<core::CpuId> cpus;
    for (const auto& cpu : value.at(key))
    {
        if (!cpu.is_number_unsigned() ||
            cpu.get<std::uint64_t>() > std::numeric_limits<core::CpuId>::max())
        {
            throw std::out_of_range(key);
        }

        cpus.push_back(static_cast<core::CpuId>(cpu.get<std::uint64_t>()));
    }

    return cpus;
}

auto toJson(const core::MigrationEvent& migration) -> json
{
    return json{
        {"timestamp_ns", migration.timestamp_ns},
        {"pid", migration.pid},
        {"tid", migration.tid},
        {"src_cpu", migration.src_cpu},
        {"dst_cpu", migration.dst_cpu},
        {"comm", migration.commAsStringView()},
    };
}

auto toJson(const core::PmuSample& sample) -> json
{
    return json{
        {"timestamp_ns", sample.timestamp_ns},
        {"tid", sample.tid},
        {"cpu_id", sample.cpu_id},
        {"instructions", sample.instructions},
        {"cycles", sample.cycles},
        {"llc_misses", sample.llc_misses},
        {"llc_references", sample.llc_references},
        {"branch_misses", sample.branch_misses},
        {"running_ns", sample.running_ns},
    };
}

auto toJson(const core::CpuSample& sample) -> json
{
    return json{
        {"timestamp_ns", sample.timestamp_ns},
        {"cpu_id", sample.cpu_id},
        {"busy_ns", sample.busy_ns},
    };
}

auto migrationFromJson(const json& value) -> core::MigrationEvent
{
    core::MigrationEvent migration{
        .timestamp_ns = unsignedField<std::uint64_t>(value, "timestamp_ns"),
        .pid = unsignedField<std::uint32_t>(value, "pid"),
        .tid = unsignedField<std::uint32_t>(value, "tid"),
        .src_cpu = unsignedField<core::CpuId>(value, "src_cpu"),
        .dst_cpu = unsignedField<core::CpuId>(value, "dst_cpu"),
        .comm = {},
    };

    // Keep the terminating null that commAsStringView() relies on
    auto comm = value.at("comm").get<std::string>();
    std::copy_n(comm.begin(), std::min(comm.size(), migration.comm.size() - 1),
                migration.comm.begin());
    return migration;
}

auto sampleFromJson(const json& value) -> core::PmuSample
{
    return core::PmuSample{
        .timestamp_ns = unsignedField<std::uint64_t>(value, "timestamp_ns"),
        .tid = unsignedField<std::uint32_t>(value, "tid"),
        .cpu_id = unsignedField<core::CpuId>(value, "cpu_id"),
        .instructions = unsignedField<std::uint64_t>(value, "instructions"),
        .cycles = unsignedField<std::uint64_t>(value, "cycles"),
        .llc_misses = unsignedField<std::uint64_t>(value, "llc_misses"),
        .llc_references = unsignedField<std::uint64_t>(value, "llc_references"),
        .branch_misses = unsignedField<std::uint64_t>(value, "branch_misses"),
        .running_ns = unsignedField<std::uint64_t>(value, "running_ns"),
    };
}

auto cpuSampleFromJson(const json& value) -> core::CpuSample
{
    return core::CpuSample{
        .timestamp_ns = unsignedField<std::uint64_t>(value, "timestamp_ns"),
        .cpu_id = unsignedField<core::CpuId>(value, "cpu_id"),
        .busy_ns = unsignedField<std::uint64_t>(value, "busy_ns"),
    };
}

auto topologyFromJson(const json& value) -> core::TopologyMap
{
    return core::TopologyMap{cpuList(value, "p_cores"), cpuList(value, "e_cores"),
                             cpuList(value, "physical_core_ids")};
}

auto recordingFromJson(const json& value) -> std::expected<Recording, RecordingError>
{
    if (value.at("format").get<std::string>() != kFormatName ||
        unsignedField<std::uint32_t>(value, "version") != kRecordingVersion)
    {
        return std::unexpected(RecordingError::kUnsupportedVersion);
    }

    Recording recording{
        .topology = topologyFromJson(value.at("topology")),
        .duration_ns = unsignedField<std::uint64_t>(value, "duration_ns"),
        .events = {},
        .thread_names = {},
    };

    for (const auto& thread : value.at("threads"))
    {
        recording.thread_names.emplace(unsignedField<std::uint32_t>(thread, "tid"),
                                       thread.at("name").get<std::string>());
    }

    for (const auto& migration : value.at("migrations"))
    {
        recording.events.addMigration(migrationFromJson(migration));
    }

    for (const auto& sample : value.at("samples"))
    {
        recording.events.addPmuSample(sampleFromJson(sample));
    }

    for (const auto& sample : value.at("cpu_samples"))
    {
        recording.events.addCpuSample(cpuSampleFromJson(sample));
    }

    return recording;
}

}  // namespace

auto serializeRecording(const Recording& recording) -> std::string
{
    auto threads = json::array();
    for (const auto& [tid, name] : recording.thread_names)
    {
        threads.push_back(json{{"tid", tid}, {"name", name}});
    }

    auto migrations = json::array();
    for (const auto& migration : recording.events.allMigrations())
    {
        migrations.push_back(toJson(migration));
    }

    auto samples = json::array();
    for (const auto& sample : recording.events.allPmuSamples())
    {
        samples.push_back(toJson(sample));
    }

    auto cpu_samples = json::array();
    for (const auto& sample : recording.events.allCpuSamples())
    {
        cpu_samples.push_back(toJson(sample));
    }

    json document{
        {"format", kFormatName},
        {"version", kRecordingVersion},
        {"duration_ns", recording.duration_ns},
        {"topology",
         {{"p_cores", recording.topology.getPCores()},
          {"e_cores", recording.topology.getECores()},
          {"physical_core_ids", recording.topology.getPhysicalCoreIds()}}},
        {"threads", std::move(threads)},
        {"migrations", std::move(migrations)},
        {"samples", std::move(samples)},
        {"cpu_samples", std::move(cpu_samples)},
    };

    return document.dump();
}

auto parseRecording(std::string_view text) -> std::expected<Recording, RecordingError>
{
    auto document = json::parse(text, nullptr, false);
    if (document.is_discarded())
    {
        return std::unexpected(RecordingError::kMalformed);
    }

    try
    {
        return recordingFromJson(document);
    }
    catch (const json::exception&)
    {
        return std::unexpected(RecordingError::kMalformed);
    }
    catch (const std::out_of_range&)
    {
        return std::unexpected(RecordingError::kMalformed);
    }
}

auto saveRecording(const Recording& recording, const std::filesystem::path& path)
    -> std::expected<void, RecordingError>
{
    auto temporary = path;
    temporary += ".tmp";

    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << serializeRecording(recording);
        file.close();
        if (!file)
        {
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return std::unexpected(RecordingError::kCannotWrite);
        }
    }

    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error)
    {
        std::filesystem::remove(temporary, error);
        return std::unexpected(RecordingError::kCannotWrite);
    }

    return {};
}

auto loadRecording(const std::filesystem::path& path) -> std::expected<Recording, RecordingError>
{
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error))
    {
        return std::unexpected(RecordingError::kCannotRead);
    }

    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return std::unexpected(RecordingError::kCannotRead);
    }

    try
    {
        std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        if (file.bad())
        {
            return std::unexpected(RecordingError::kCannotRead);
        }

        return parseRecording(text);
    }
    catch (const std::ios_base::failure&)
    {
        return std::unexpected(RecordingError::kCannotRead);
    }
}

}  // namespace threveal::storage
