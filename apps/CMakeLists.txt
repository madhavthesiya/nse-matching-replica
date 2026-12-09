add_executable(diff_fuzz diff_fuzz.cpp)
target_link_libraries(diff_fuzz PRIVATE nse_testkit nse_warnings)
