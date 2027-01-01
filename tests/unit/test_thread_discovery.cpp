/**
 *  @file       test_thread_discovery.cpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Unit tests for thread discovery.
 */

#include "threveal/collection/thread_discovery.hpp"

#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <fcntl.h>
#include <pthread.h>
#include <string>
#include <sys/resource.h>
#include <sys/types.h>
#include <system_error>
#include <thread>
#include <unistd.h>

using threveal::collection::listThreads;
using threveal::collection::readThreadName;

TEST_CASE("listThreads includes the calling thread", "[collection][thread_discovery]")
{
    auto tids = listThreads(getpid());

    REQUIRE(tids.has_value());
    REQUIRE(std::ranges::contains(*tids, gettid()));
}

TEST_CASE("listThreads includes every thread of the process", "[collection][thread_discovery]")
{
    std::atomic<pid_t> other_tid{0};
    std::atomic<bool> done{false};
    std::jthread other(
        [&]
        {
            other_tid = gettid();
            while (!done)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

    while (other_tid == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    auto tids = listThreads(getpid());
    done = true;

    REQUIRE(tids.has_value());
    REQUIRE(std::ranges::contains(*tids, gettid()));
    REQUIRE(std::ranges::contains(*tids, other_tid.load()));
    REQUIRE(std::ranges::is_sorted(*tids));
}

TEST_CASE("listThreads reports a process that does not exist", "[collection][thread_discovery]")
{
    auto tids = listThreads(999'999'999);

    REQUIRE_FALSE(tids.has_value());
    REQUIRE(tids.error() == std::errc::no_such_file_or_directory);
}

TEST_CASE("listThreads reports a different error when out of file descriptors",
          "[collection][thread_discovery]")
{
    // Every descriptor below the lowest free one is in use, so this limit blocks new ones
    int lowest_free = open("/dev/null", O_RDONLY);
    REQUIRE(lowest_free >= 0);
    close(lowest_free);

    rlimit original{};
    REQUIRE(getrlimit(RLIMIT_NOFILE, &original) == 0);
    rlimit exhausted = original;
    exhausted.rlim_cur = static_cast<rlim_t>(lowest_free);
    REQUIRE(setrlimit(RLIMIT_NOFILE, &exhausted) == 0);

    auto tids = listThreads(getpid());
    setrlimit(RLIMIT_NOFILE, &original);

    REQUIRE_FALSE(tids.has_value());
    REQUIRE(tids.error() != std::errc::no_such_file_or_directory);
}

TEST_CASE("readThreadName reads the name a thread gave itself", "[collection][thread_discovery]")
{
    std::atomic<pid_t> named_tid{0};
    std::atomic<bool> done{false};
    std::jthread named(
        [&]
        {
            pthread_setname_np(pthread_self(), "threveal-test");
            named_tid = gettid();
            while (!done)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

    while (named_tid == 0)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    auto name = readThreadName(getpid(), named_tid);
    done = true;

    REQUIRE(name == std::string("threveal-test"));
}

TEST_CASE("readThreadName reports a thread that does not exist", "[collection][thread_discovery]")
{
    REQUIRE_FALSE(readThreadName(getpid(), 999'999'999).has_value());
}
