cmake_minimum_required(VERSION 3.25)

# Auto-detect vcpkg if VCPKG_ROOT is not set
if(NOT DEFINED ENV{VCPKG_ROOT})
  if(EXISTS "$ENV{HOME}/vcpkg/scripts/buildsystems/vcpkg.cmake")
    set(ENV{VCPKG_ROOT} "$ENV{HOME}/vcpkg")
    message(STATUS "Auto-detected VCPKG_ROOT: $ENV{HOME}/vcpkg")
  endif()
endif()

project(
  threveal
  VERSION 0.1.0
  DESCRIPTION "Hybrid core migration profiler for Intel Alder Lake/Raptor Lake CPUs"
  LANGUAGES CXX
)

# Prevent in-source builds
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed. Use cmake --preset <preset>")
endif()

# C++23 requirement
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Export compile commands for clang-tidy and IDEs
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Add custom CMake modules
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# eBPF support (requires system libbpf-dev and bpftool)
option(THREVEAL_ENABLE_BPF "Enable eBPF-based migration tracking" ON)

if(THREVEAL_ENABLE_BPF)
  find_package(LibBpf REQUIRED)
  include(BpfHelpers)
  message(STATUS "eBPF support enabled")
  message(STATUS "  LibBpf include: ${LIBBPF_INCLUDE_DIRS}")
  message(STATUS "  LibBpf library: ${LIBBPF_LIBRARIES}")

  # Generate vmlinux.h from kernel BTF at configure time
  set(VMLINUX_H "${CMAKE_SOURCE_DIR}/bpf/vmlinux.h")
  if(NOT EXISTS ${VMLINUX_H})
    bpf_generate_vmlinux_h(${VMLINUX_H})
  else()
    message(STATUS "Using existing vmlinux.h at ${VMLINUX_H}")
  endif()

  # BPF include directories
  set(BPF_INCLUDE_DIRS
    ${CMAKE_SOURCE_DIR}/bpf
    ${LIBBPF_INCLUDE_DIRS}
  )

  # Compile migration_tracker BPF program
  bpf_compile_program(migration_tracker_bpf
    SOURCE ${CMAKE_SOURCE_DIR}/bpf/migration_tracker.bpf.c
    OUTPUT ${CMAKE_BINARY_DIR}/bpf/migration_tracker.bpf.o
    INCLUDE_DIRS ${BPF_INCLUDE_DIRS}
  )

  # Generate BPF skeleton header for C++ integration
  bpf_generate_skeleton(migration_tracker_skel
    INPUT ${CMAKE_BINARY_DIR}/bpf/migration_tracker.bpf.o
    OUTPUT ${CMAKE_BINARY_DIR}/bpf/migration_tracker.skel.h
    DEPENDS migration_tracker_bpf
  )
endif()

# Project options
option(THREVEAL_ENABLE_TESTING "Enable unit tests" ON)
option(THREVEAL_ENABLE_SANITIZERS "Enable address and undefined behavior sanitizers" OFF)

# Compiler warnings
add_compile_options(
  -Wall
  -Wextra
  -Wpedantic
  -Werror=return-type
  -Wconversion
  -Wsign-conversion
  -Wnon-virtual-dtor
  -Wold-style-cast
  -Woverloaded-virtual
)

# Sanitizers (debug builds)
if(THREVEAL_ENABLE_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# Find dependencies
find_package(fmt CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)

# Include directories
include_directories(${CMAKE_SOURCE_DIR}/include)

# Core library
add_library(threveal_core STATIC
  src/core/topology.cpp
  src/core/events.cpp
  src/analysis/event_store.cpp
  src/analysis/migration_analyzer.cpp
  src/analysis/placement_profile.cpp
  src/analysis/pmu_interpolation.cpp
  src/analysis/recommendation.cpp
  src/analysis/time_windows.cpp
  src/storage/recording.cpp
  src/output/text_report.cpp
  src/collection/perf_event.cpp
  src/collection/thread_cpu.cpp
  src/collection/thread_discovery.cpp
  src/collection/pmu_counter.cpp
  src/collection/pmu_group.cpp
  src/collection/pmu_sampler.cpp
  src/collection/cpu_sampler.cpp
)
target_link_libraries(threveal_core PUBLIC fmt::fmt PRIVATE nlohmann_json::nlohmann_json)

# eBPF-dependent library (separate to allow building without BPF support)
if(THREVEAL_ENABLE_BPF)
  add_library(threveal_bpf STATIC
    src/collection/ebpf_loader.cpp
    src/collection/migration_tracker.cpp
    src/recorder/recorder.cpp
  )

  # Include directories for BPF skeleton and common headers
  target_include_directories(threveal_bpf PRIVATE
    ${CMAKE_BINARY_DIR}/bpf
    ${CMAKE_SOURCE_DIR}/bpf
  )

  # Link against libbpf and core library
  target_link_libraries(threveal_bpf
    PUBLIC threveal_core
    PRIVATE LibBpf::LibBpf
  )

  # Ensure BPF skeleton is generated before compiling
  add_dependencies(threveal_bpf migration_tracker_skel)

  # Command-line tool
  add_executable(threveal src/main.cpp)
  target_link_libraries(threveal PRIVATE threveal_bpf CLI11::CLI11)
endif()

# Testing
if(THREVEAL_ENABLE_TESTING)
  enable_testing()
  find_package(Catch2 3 CONFIG REQUIRED)

  add_executable(test_topology
    tests/unit/test_topology.cpp
  )
  target_link_libraries(test_topology PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_events
    tests/unit/test_events.cpp
  )
  target_link_libraries(test_events PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_event_store
    tests/unit/test_event_store.cpp
  )
  target_link_libraries(test_event_store PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_errors
    tests/unit/test_errors.cpp
  )
  target_link_libraries(test_errors PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_pmu_counter
    tests/unit/test_pmu_counter.cpp
  )
  target_link_libraries(test_pmu_counter PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_pmu_group
    tests/unit/test_pmu_group.cpp
  )
  target_link_libraries(test_pmu_group PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_pmu_sampler
    tests/unit/test_pmu_sampler.cpp
  )
  target_link_libraries(test_pmu_sampler PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_cpu_sampler
    tests/unit/test_cpu_sampler.cpp
  )
  target_link_libraries(test_cpu_sampler PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_perf_event
    tests/unit/test_perf_event.cpp
  )
  target_link_libraries(test_perf_event PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_thread_cpu
    tests/unit/test_thread_cpu.cpp
  )
  target_link_libraries(test_thread_cpu PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_thread_discovery
    tests/unit/test_thread_discovery.cpp
  )
  target_link_libraries(test_thread_discovery PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_pmu_interpolation
    tests/unit/test_pmu_interpolation.cpp
  )
  target_link_libraries(test_pmu_interpolation PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_time_windows
    tests/unit/test_time_windows.cpp
  )
  target_link_libraries(test_time_windows PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_placement_profile
    tests/unit/test_placement_profile.cpp
  )
  target_link_libraries(test_placement_profile PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_recording
    tests/unit/test_recording.cpp
  )
  target_link_libraries(test_recording PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_text_report
    tests/unit/test_text_report.cpp
  )
  target_link_libraries(test_text_report PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_migration_analyzer
    tests/unit/test_migration_analyzer.cpp
  )
  target_link_libraries(test_migration_analyzer PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_executable(test_recommendation
    tests/unit/test_recommendation.cpp
  )
  target_link_libraries(test_recommendation PRIVATE
    threveal_core
    Catch2::Catch2WithMain
  )

  add_test(NAME topology_tests COMMAND test_topology)
  add_test(NAME events_tests COMMAND test_events)
  add_test(NAME event_store_tests COMMAND test_event_store)
  add_test(NAME errors_tests COMMAND test_errors)
  add_test(NAME pmu_counter_tests COMMAND test_pmu_counter)
  add_test(NAME pmu_group_tests COMMAND test_pmu_group)
  add_test(NAME pmu_sampler_tests COMMAND test_pmu_sampler)
  add_test(NAME cpu_sampler_tests COMMAND test_cpu_sampler)
  add_test(NAME perf_event_tests COMMAND test_perf_event)
  add_test(NAME thread_cpu_tests COMMAND test_thread_cpu)
  add_test(NAME thread_discovery_tests COMMAND test_thread_discovery)
  add_test(NAME migration_analyzer_tests COMMAND test_migration_analyzer)
  add_test(NAME pmu_interpolation_tests COMMAND test_pmu_interpolation)
  add_test(NAME time_windows_tests COMMAND test_time_windows)
  add_test(NAME placement_profile_tests COMMAND test_placement_profile)
  add_test(NAME recording_tests COMMAND test_recording)
  add_test(NAME text_report_tests COMMAND test_text_report)
  add_test(NAME recommendation_tests COMMAND test_recommendation)

  if(THREVEAL_ENABLE_BPF)
    add_executable(test_ebpf_loader
      tests/unit/test_ebpf_loader.cpp
    )
    target_link_libraries(test_ebpf_loader PRIVATE
      threveal_bpf
      Catch2::Catch2WithMain
    )

    add_executable(test_migration_tracker
      tests/unit/test_migration_tracker.cpp
    )
    target_link_libraries(test_migration_tracker PRIVATE
      threveal_bpf
      Catch2::Catch2WithMain
    )

    add_executable(test_recorder
      tests/unit/test_recorder.cpp
    )
    target_link_libraries(test_recorder PRIVATE
      threveal_bpf
      Catch2::Catch2WithMain
    )

    add_test(NAME ebpf_loader_tests COMMAND test_ebpf_loader)
    add_test(NAME migration_tracker_tests COMMAND test_migration_tracker)
    add_test(NAME recorder_tests COMMAND test_recorder)
  endif()

  # Configure AddressSanitizer to work correctly with ctest
  if(THREVEAL_ENABLE_SANITIZERS)
    set_tests_properties(topology_tests events_tests event_store_tests errors_tests pmu_counter_tests pmu_group_tests pmu_sampler_tests cpu_sampler_tests perf_event_tests thread_cpu_tests thread_discovery_tests migration_analyzer_tests pmu_interpolation_tests time_windows_tests placement_profile_tests recording_tests text_report_tests recommendation_tests PROPERTIES
      ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0"
    )
  endif()
endif()
