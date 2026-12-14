include(FetchContent)
FetchContent_Declare(Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.7.1
  GIT_SHALLOW    TRUE
  SYSTEM)
FetchContent_MakeAvailable(Catch2)

add_executable(unit_tests
  unit/test_assumptions.cpp
  unit/test_order_book.cpp
  unit/test_invariants.cpp
  unit/test_differential.cpp
  unit/test_multi_leg.cpp
  unit/test_nse_parse.cpp
  unit/test_nse_day.cpp
  unit/test_oracle_ops.cpp
  unit/test_oracle.cpp
  unit/test_oracle_fo.cpp
  unit/test_matching_replay.cpp
  unit/test_matching_replay_fo.cpp
  unit/test_report.cpp
  unit/test_timing.cpp
  unit/test_pool.cpp
  unit/test_order_index.cpp
  unit/test_price_levels.cpp
  unit/test_zero_alloc.cpp
  unit/test_auction.cpp
  unit/test_mtbt_codec.cpp
  unit/test_mtbt_master.cpp
  unit/test_book_builder.cpp
  unit/test_feed_builder.cpp
  unit/test_net_parts.cpp
  unit/test_net_loopback.cpp
  unit/test_net_recovery.cpp
  unit/test_net_snapshot.cpp
  unit/test_spsc.cpp
  unit/test_net_pipeline.cpp
  unit/test_net_reader.cpp)
target_link_libraries(unit_tests PRIVATE nse_testkit nse_data nse_replay nse_timing nse_mtbt nse_feed nse_net Catch2::Catch2WithMain nse_warnings)

include(Catch)
# Under ThreadSanitizer the binary only starts under setarch -R (see ci.yml), so it cannot be
# run at build time to list its tests: list them when ctest runs instead.
if(CMAKE_CXX_FLAGS MATCHES "sanitize=thread")
  catch_discover_tests(unit_tests DISCOVERY_MODE PRE_TEST)
else()
  catch_discover_tests(unit_tests)
endif()
