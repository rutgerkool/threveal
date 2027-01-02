/**
 *  @file       test_launcher.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for starting a program that waits until it is released.
 */

#include "threveal/recorder/launcher.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <pthread.h>
#include <signal.h>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <vector>

using threveal::recorder::LaunchedProgram;

TEST_CASE("LaunchedProgram runs the program once released", "[recorder][launcher]")
{
    std::vector<std::string> command{"sh", "-c", "exit 3"};
    auto program = LaunchedProgram::launch(command);
    REQUIRE(program.has_value());

    REQUIRE(program->release().has_value());
    auto status = program->waitForExit();

    REQUIRE(status.has_value());
    REQUIRE(WIFEXITED(*status));
    REQUIRE(WEXITSTATUS(*status) == 3);
}

TEST_CASE("LaunchedProgram holds the program until released", "[recorder][launcher]")
{
    std::vector<std::string> command{"true"};
    auto program = LaunchedProgram::launch(command);
    REQUIRE(program.has_value());

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto exe = "/proc/" + std::to_string(program->pid()) + "/exe";
    REQUIRE(std::filesystem::read_symlink(exe) == std::filesystem::read_symlink("/proc/self/exe"));

    REQUIRE(program->release().has_value());
    auto status = program->waitForExit();
    REQUIRE(status.has_value());
    REQUIRE(WIFEXITED(*status));
    REQUIRE(WEXITSTATUS(*status) == 0);
}

TEST_CASE("LaunchedProgram runs the program with no signals blocked", "[recorder][launcher]")
{
    sigset_t interrupt;
    sigemptyset(&interrupt);
    sigaddset(&interrupt, SIGINT);
    sigset_t previous;
    pthread_sigmask(SIG_BLOCK, &interrupt, &previous);

    std::vector<std::string> command{"grep", "-q", "^SigBlk:[[:space:]]*0*$", "/proc/self/status"};
    auto program = LaunchedProgram::launch(command);
    pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    REQUIRE(program.has_value());

    REQUIRE(program->release().has_value());
    auto status = program->waitForExit();

    REQUIRE(status.has_value());
    REQUIRE(WIFEXITED(*status));
    REQUIRE(WEXITSTATUS(*status) == 0);
}

TEST_CASE("LaunchedProgram ends a program that is never released", "[recorder][launcher]")
{
    auto marker = std::filesystem::temp_directory_path() / "threveal-launcher-never-released";
    std::filesystem::remove(marker);
    pid_t pid = 0;
    {
        std::vector<std::string> command{"touch", marker.string()};
        auto program = LaunchedProgram::launch(command);
        REQUIRE(program.has_value());
        pid = program->pid();
    }

    errno = 0;
    REQUIRE(kill(pid, 0) == -1);
    REQUIRE(errno == ESRCH);
    REQUIRE_FALSE(std::filesystem::exists(marker));
}
