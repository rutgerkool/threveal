/**
 *  @file       launcher.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Starting a program that waits to run until it is released.
 */

#ifndef THREVEAL_RECORDER_LAUNCHER_HPP_
#define THREVEAL_RECORDER_LAUNCHER_HPP_

#include <expected>
#include <span>
#include <string>
#include <sys/types.h>
#include <system_error>

namespace threveal::recorder
{

/**
 *  A new process that runs a program once it is released.
 */
class LaunchedProgram
{
  public:
    /**
     *  Starts a new process that waits before running a program.
     *
     *  @param      command  The program, looked up in PATH, followed by its arguments.
     *  @return     The waiting process, or the reason it could not be created.
     */
    [[nodiscard]] static auto launch(std::span<const std::string> command)
        -> std::expected<LaunchedProgram, std::error_code>;

    /**
     *  Ends the process and waits for it if it was never released.
     */
    ~LaunchedProgram();

    /**
     *  Move constructor.
     *
     *  @param      other  Program to move from.
     */
    LaunchedProgram(LaunchedProgram&& other) noexcept;

    LaunchedProgram(const LaunchedProgram&) = delete;
    auto operator=(const LaunchedProgram&) -> LaunchedProgram& = delete;
    auto operator=(LaunchedProgram&&) -> LaunchedProgram& = delete;

    /**
     *  @return     The process ID, which stays the same once the program runs.
     */
    [[nodiscard]] auto pid() const noexcept -> pid_t;

    /**
     *  Lets the program run.
     *
     *  @return     Nothing, or the reason the process could not be released.
     */
    [[nodiscard]] auto release() -> std::expected<void, std::error_code>;

    /**
     *  Waits for the process to end.
     *
     *  @return     Its status as waitpid() reports it, or the reason waiting failed.
     */
    [[nodiscard]] auto waitForExit() const -> std::expected<int, std::error_code>;

  private:
    LaunchedProgram(pid_t pid, int release_fd) noexcept;

    pid_t pid_;
    int release_fd_;
};

}  // namespace threveal::recorder

#endif  // THREVEAL_RECORDER_LAUNCHER_HPP_
