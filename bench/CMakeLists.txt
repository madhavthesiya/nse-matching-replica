include(FetchContent)
set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(benchmark
  GIT_REPOSITORY https://github.com/google/benchmark.git
  GIT_TAG        v1.9.1
  GIT_SHALLOW    TRUE
  SYSTEM)
FetchContent_MakeAvailable(benchmark)

add_executable(bench_order_book bench_order_book.cpp)
target_link_libraries(bench_order_book PRIVATE nse_matching benchmark::benchmark nse_warnings)

find_package(Threads REQUIRED)
add_executable(bench_spsc bench_spsc.cpp)
target_link_libraries(bench_spsc PRIVATE nse_net benchmark::benchmark Threads::Threads nse_warnings)
