/**
 *  @file       test_launcher.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for starting a program that waits until it is released.
 */

#include "threveal/recorder/launcher.hpp"

#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <filesystem>
#include <signal.h>
#include <string>
#include <sys/types.h>
#include <vector>

using threveal::recorder::LaunchedProgram;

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
