/**
 *  @file       recorder.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Recording of a running process's migrations and performance.
 */

#ifndef THREVEAL_RECORDER_RECORDER_HPP_
#define THREVEAL_RECORDER_RECORDER_HPP_

#include "threveal/storage/recording.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <stop_token>
#include <sys/types.h>

namespace threveal::recorder
{

/**
 *  Reasons a recording cannot be made.
 */
enum class RecorderError : std::uint8_t
{
    /**
     *  The process to record does not exist.
     */
    kProcessNotFound = 0,

    /**
     *  The CPU topology of this machine could not be detected.
     */
    kTopologyUnavailable = 1,

    /**
     *  The eBPF migration tracker could not be loaded or started.
     */
    kTrackerUnavailable = 2,

    /**
     *  How busy each CPU is could not be read.
     */
    kCpuActivityUnavailable = 3,
};

/**
 *  Settings for recording a process.
 */
struct RecorderOptions
{
    /**
     *  The process to record.
     */
    pid_t pid = 0;

    /**
     *  How long to record before stopping on its own.
     */
    std::chrono::nanoseconds duration = std::chrono::seconds(10);

    /**
     *  How often each thread's PMU counters are sampled.
     */
    std::chrono::microseconds sample_interval = std::chrono::milliseconds(1);

    /**
     *  Called once, as soon as the process's threads are being sampled.
     */
    std::function<void()> on_ready = nullptr;
};

/**
 *  Records a process until the duration has passed, the process exits or a stop is requested.
 *
 *  @param      options  What to record and for how long.
 *  @param      stop     Requests an early stop, for example on Ctrl-C.
 *  @return     The recording, or the reason it could not be made.
 */
[[nodiscard]] auto recordProcess(const RecorderOptions& options, const std::stop_token& stop)
    -> std::expected<storage::Recording, RecorderError>;

}  // namespace threveal::recorder

#endif  // THREVEAL_RECORDER_RECORDER_HPP_
