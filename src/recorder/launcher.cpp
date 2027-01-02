/**
 *  @file       launcher.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Implementation of starting a program that waits to run until it is released.
 */

#include "threveal/recorder/launcher.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <expected>
#include <span>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace threveal::recorder
{

namespace
{

/**
 *  Exit status of a process whose program never ran, as shells use for a missing command.
 */
constexpr int kNotStartedStatus = 127;

auto lastError() -> std::error_code
{
    return {errno, std::system_category()};
}

[[noreturn]] void runWhenReleased(int release_fd, std::vector<char*>& argv)
{
    char released = 0;
    if (read(release_fd, &released, 1) == 1)
    {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        execvp(argv.front(), argv.data());
    }

    _exit(kNotStartedStatus);
}

}  // namespace

auto LaunchedProgram::launch(std::span<const std::string> command)
    -> std::expected<LaunchedProgram, std::error_code>
{
    std::vector<std::string> args(command.begin(), command.end());
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args)
    {
        argv.push_back(arg.data());
    }

    argv.push_back(nullptr);

    std::array<int, 2> sockets{};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets.data()) != 0)
    {
        return std::unexpected(lastError());
    }

    pid_t pid = fork();
    if (pid < 0)
    {
        auto error = lastError();
        close(sockets[0]);
        close(sockets[1]);
        return std::unexpected(error);
    }

    if (pid == 0)
    {
        close(sockets[1]);
        runWhenReleased(sockets[0], argv);
    }

    close(sockets[0]);
    return LaunchedProgram(pid, sockets[1]);
}

LaunchedProgram::LaunchedProgram(pid_t pid, int release_fd) noexcept
    : pid_(pid), release_fd_(release_fd)
{
}

LaunchedProgram::LaunchedProgram(LaunchedProgram&& other) noexcept
    : pid_(other.pid_), release_fd_(std::exchange(other.release_fd_, -1))
{
}

LaunchedProgram::~LaunchedProgram()
{
    if (release_fd_ < 0)
    {
        return;
    }

    close(release_fd_);
    int status = 0;
    waitpid(pid_, &status, 0);
}

auto LaunchedProgram::pid() const noexcept -> pid_t
{
    return pid_;
}

auto LaunchedProgram::release() -> std::expected<void, std::error_code>
{
    if (release_fd_ < 0)
    {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    }

    constexpr char kReleased = 1;
    auto sent = send(release_fd_, &kReleased, 1, MSG_NOSIGNAL);
    auto error = lastError();
    close(release_fd_);
    release_fd_ = -1;
    if (sent != 1)
    {
        return std::unexpected(error);
    }

    return {};
}

auto LaunchedProgram::waitForExit() const -> std::expected<int, std::error_code>
{
    int status = 0;
    if (waitpid(pid_, &status, 0) < 0)
    {
        return std::unexpected(lastError());
    }

    return status;
}

}  // namespace threveal::recorder
