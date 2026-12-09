cmake_minimum_required(VERSION 3.25)
project(nse_matching_replica VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(NSE_WERROR     "Treat compiler warnings as errors (on in CI)"     OFF)
option(NSE_INVARIANTS "Enable expensive book invariant checks"           OFF)
option(NSE_BUILD_TESTS "Build the test suite"                            ON)
option(NSE_BUILD_BENCH "Build micro-benchmarks (Google Benchmark)"       OFF)

# Warnings for our own code only. Third-party targets (Catch2) are added as SYSTEM
# and never link this target, so their headers don't trip -Wconversion etc.
add_library(nse_warnings INTERFACE)
target_compile_options(nse_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wnon-virtual-dtor
  -Wold-style-cast -Woverloaded-virtual -Wnull-dereference -Wimplicit-fallthrough
  $<$<BOOL:${NSE_WERROR}>:-Werror>)

add_library(nse_options INTERFACE)
target_compile_definitions(nse_options INTERFACE
  $<$<BOOL:${NSE_INVARIANTS}>:NSE_INVARIANTS=1>)

add_subdirectory(src)
add_subdirectory(apps)

if(NSE_BUILD_BENCH)
  add_subdirectory(bench)
endif()

if(NSE_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
