/**
 *  @file       thread_discovery.hpp
 *  @author     Rutger Kool <rutgerkool@gmail.com>
 *
 *  Discovery of the threads of a running process.
 */

#ifndef THREVEAL_COLLECTION_THREAD_DISCOVERY_HPP_
#define THREVEAL_COLLECTION_THREAD_DISCOVERY_HPP_

#include <expected>
#include <sys/types.h>
#include <system_error>
#include <vector>

namespace threveal::collection
{

/**
 *  Lists the threads of a process.
 *
 *  @param      pid  The process ID.
 *  @return     The thread IDs in ascending order, or the error that prevented listing
 *              them: std::errc::no_such_file_or_directory if the process does not exist.
 */
[[nodiscard]] auto listThreads(pid_t pid) -> std::expected<std::vector<pid_t>, std::error_code>;

}  // namespace threveal::collection

#endif  // THREVEAL_COLLECTION_THREAD_DISCOVERY_HPP_
