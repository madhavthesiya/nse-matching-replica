include(FetchContent)
FetchContent_Declare(Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.7.1
  GIT_SHALLOW    TRUE
  SYSTEM)
FetchContent_MakeAvailable(Catch2)

add_executable(unit_tests
  unit/test_assumptions.cpp)
target_link_libraries(unit_tests PRIVATE Catch2::Catch2WithMain nse_warnings nse_options)

include(Catch)
catch_discover_tests(unit_tests)
