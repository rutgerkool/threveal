/**
 *  @file       main.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Entry point of Threveal.
 */

#include "threveal/analysis/migration_analyzer.hpp"
#include "threveal/analysis/placement_profile.hpp"
#include "threveal/collection/thread_cpu.hpp"
#include "threveal/core/topology.hpp"
#include "threveal/core/types.hpp"
#include "threveal/output/text_report.hpp"
#include "threveal/recorder/launcher.hpp"
#include "threveal/recorder/recorder.hpp"
#include "threveal/storage/recording.hpp"

#include <CLI/CLI.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <exception>
#include <expected>
#include <fmt/format.h>
#include <optional>
#include <pthread.h>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <thread>
#include <vector>

namespace
{

using threveal::recorder::RecorderError;
using threveal::storage::RecordingError;

constexpr int kExitSuccess = 0;
constexpr int kExitFailure = 1;

/**
 *  Arguments of the record command.
 */
struct RecordArgs
{
    pid_t pid = 0;
    std::vector<std::string> command;
    double duration_s = 10.0;
    std::string output = "threveal-recording.json";
};

/**
 *  Requests a stop when SIGINT or SIGTERM arrives, for as long as it exists
 */
class InterruptWatcher
{
  public:
    InterruptWatcher()
    {
        sigemptyset(&signals_);
        sigaddset(&signals_, SIGINT);
        sigaddset(&signals_, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &signals_, nullptr);

        watcher_ = std::jthread(
            [this](const std::stop_token& own_stop)
            {
                watch(own_stop);
            });
    }

    InterruptWatcher(const InterruptWatcher&) = delete;
    InterruptWatcher(InterruptWatcher&&) = delete;
    auto operator=(const InterruptWatcher&) -> InterruptWatcher& = delete;
    auto operator=(InterruptWatcher&&) -> InterruptWatcher& = delete;
    ~InterruptWatcher() = default;

    [[nodiscard]] auto token() const -> std::stop_token
    {
        return interrupt_.get_token();
    }

  private:
    void watch(const std::stop_token& own_stop)
    {
        constexpr timespec kCheckInterval{.tv_sec = 0, .tv_nsec = 100'000'000};
        while (!own_stop.stop_requested())
        {
            if (sigtimedwait(&signals_, nullptr, &kCheckInterval) > 0)
            {
                interrupt_.request_stop();
                return;
            }
        }
    }

    sigset_t signals_{};
    std::stop_source interrupt_;
    std::jthread watcher_;
};

/**
 *  Accepts only numbers greater than zero.
 */
const CLI::Validator kPositive(
    [](const std::string& value) -> std::string
    {
        double number = 0.0;
        if (!CLI::detail::lexical_cast(value, number) || !(number > 0.0))
        {
            return "must be greater than 0";
        }

        return {};
    },
    "POSITIVE");

auto describe(RecorderError error) -> std::string_view
{
    switch (error)
    {
        case RecorderError::kProcessNotFound:
            return "the process does not exist";
        case RecorderError::kTopologyUnavailable:
            return "no hybrid CPU topology found (P-cores and E-cores)";
        case RecorderError::kTrackerUnavailable:
            return "could not load the eBPF migration tracker (run as root)";
        case RecorderError::kCpuActivityUnavailable:
            return "could not read how busy each CPU is";
    }

    return "unknown error";
}

auto describe(RecordingError error) -> std::string_view
{
    switch (error)
    {
        case RecordingError::kMalformed:
            return "the file is not a valid recording";
        case RecordingError::kUnsupportedVersion:
            return "the recording was made by an incompatible version";
        case RecordingError::kCannotRead:
            return "the file could not be read";
        case RecordingError::kCannotWrite:
            return "the file could not be written";
    }

    return "unknown error";
}

/**
 *  Warns when a process may only run on one core type, so it cannot migrate between them.
 */
void warnIfSingleCoreType(pid_t pid)
{
    auto topology = threveal::core::TopologyMap::loadFromSysfs();
    auto allowed = threveal::collection::readAllowedCpus(pid);
    if (!topology || !allowed)
    {
        return;
    }

    auto includes_any = [&allowed](std::span<const threveal::core::CpuId> cores)
    {
        return std::ranges::any_of(cores,
                                   [&allowed](auto cpu)
                                   {
                                       return std::ranges::contains(*allowed, cpu);
                                   });
    };

    bool p_cores = includes_any(topology->getPCores());
    bool e_cores = includes_any(topology->getECores());
    if (p_cores && e_cores)
    {
        return;
    }

    std::vector<threveal::core::CpuId> all_cpus(topology->getPCores().begin(),
                                                topology->getPCores().end());
    all_cpus.insert(all_cpus.end(), topology->getECores().begin(), topology->getECores().end());

    fmt::print(stderr,
               "threveal: warning: process {} may only run on CPUs {} ({} only), so it cannot "
               "migrate between P-cores and E-cores\n"
               "threveal: allow all CPUs with: taskset -apc {} {}\n",
               pid, threveal::core::formatCpuList(*allowed), p_cores ? "P-cores" : "E-cores",
               threveal::core::formatCpuList(all_cpus), pid);
}

/**
 *  Turns how a started program ended into an exit code, the way a shell does.
 */
auto exitCodeOf(const std::expected<int, std::error_code>& status) -> int
{
    constexpr int kSignalExitBase = 128;
    if (status && WIFEXITED(*status))
    {
        return WEXITSTATUS(*status);
    }

    if (status && WIFSIGNALED(*status))
    {
        return kSignalExitBase + WTERMSIG(*status);
    }

    return kExitFailure;
}

auto runRecord(const RecordArgs& args) -> int
{
    InterruptWatcher interrupts;

    std::optional<threveal::recorder::LaunchedProgram> program;
    auto pid = args.pid;
    if (!args.command.empty())
    {
        auto launched = threveal::recorder::LaunchedProgram::launch(args.command);
        if (!launched)
        {
            fmt::print(stderr, "threveal: cannot start {}: {}\n", args.command.front(),
                       launched.error().message());
            return kExitFailure;
        }

        program.emplace(std::move(*launched));
        pid = program->pid();
    }

    fmt::print("Recording process {} for up to {} s, press Ctrl-C to stop early\n", pid,
               args.duration_s);
    std::fflush(stdout);
    warnIfSingleCoreType(pid);

    auto duration = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::duration<double>(args.duration_s));
    threveal::recorder::RecorderOptions options{.pid = pid, .duration = duration};

    std::atomic<bool> exited = false;
    std::expected<int, std::error_code> status = std::unexpected(std::error_code{});
    std::jthread waiter;
    if (program)
    {
        options.on_ready = [&]
        {
            if (program->release())
            {
                waiter = std::jthread(
                    [&]
                    {
                        status = program->waitForExit();
                        exited = true;
                    });
            }
        };
    }

    auto recording = threveal::recorder::recordProcess(options, interrupts.token());
    if (!recording)
    {
        fmt::print(stderr, "threveal: cannot record: {}\n", describe(recording.error()));
        return kExitFailure;
    }

    auto saved = threveal::storage::saveRecording(*recording, args.output);
    if (!saved)
    {
        fmt::print(stderr, "threveal: cannot save {}: {}\n", args.output, describe(saved.error()));
        return kExitFailure;
    }

    fmt::print("Recorded {} migrations and {} samples over {:.2f} s to {}\n",
               recording->events.migrationCount(), recording->events.pmuSampleCount(),
               static_cast<double>(recording->duration_ns) / 1e9, args.output);
    if (!waiter.joinable())
    {
        return kExitSuccess;
    }

    if (!exited)
    {
        fmt::print("Waiting for process {} to exit\n", pid);
    }

    waiter.join();
    return exitCodeOf(status);
}

auto runAnalyze(const std::string& path) -> int
{
    auto recording = threveal::storage::loadRecording(path);
    if (!recording)
    {
        fmt::print(stderr, "threveal: cannot load {}: {}\n", path, describe(recording.error()));
        return kExitFailure;
    }

    threveal::analysis::MigrationAnalyzer analyzer(recording->events, recording->topology);
    auto result = analyzer.analyze();
    auto placement = threveal::analysis::profilePlacement(recording->events, recording->topology);
    fmt::print("{}", threveal::output::formatTextReport(result, recording->duration_ns, placement,
                                                        recording->thread_names));
    return kExitSuccess;
}

auto run(int argc, char** argv) -> int
{
    CLI::App app{"Threveal: hybrid core migration profiler"};
    app.require_subcommand(1);

    RecordArgs record_args;
    auto* record =
        app.add_subcommand("record", "Record a running process, or start a program and record it");
    auto* pid =
        record->add_option("-p,--pid", record_args.pid, "Process to record")->check(kPositive);
    auto* command = record->add_option("command", record_args.command,
                                       "Program and arguments to start, after --");
    pid->excludes(command);
    record->add_option("-d,--duration", record_args.duration_s, "Seconds to record at most")
        ->check(kPositive)
        ->capture_default_str();
    record->add_option("-o,--output", record_args.output, "Recording file to write")
        ->capture_default_str();

    std::string analyze_path;
    auto* analyze =
        app.add_subcommand("analyze", "Report the migrations and their impact in a recording");
    analyze->add_option("recording", analyze_path, "Recording file to analyze")->required();

    CLI11_PARSE(app, argc, argv);

    if (*record)
    {
        if (record_args.pid == 0 && record_args.command.empty())
        {
            fmt::print(stderr, "threveal: record needs -p or a program to start after --\n");
            return kExitFailure;
        }

        return runRecord(record_args);
    }

    if (*analyze)
    {
        return runAnalyze(analyze_path);
    }

    return kExitSuccess;
}

}  // namespace

auto main(int argc, char** argv) -> int
{
    try
    {
        return run(argc, argv);
    }
    catch (const std::exception& error)
    {
        fmt::print(stderr, "threveal: {}\n", error.what());
        return kExitFailure;
    }
}
