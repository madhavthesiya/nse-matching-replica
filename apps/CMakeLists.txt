add_executable(diff_fuzz diff_fuzz.cpp)
target_link_libraries(diff_fuzz PRIVATE nse_testkit nse_warnings)

add_executable(nse_stats nse_stats.cpp nse_stats_fo.cpp)
target_link_libraries(nse_stats PRIVATE nse_data nse_warnings)

add_executable(replicate replicate.cpp)
target_link_libraries(replicate PRIVATE nse_replay nse_warnings)

add_executable(mtbt_encode mtbt_encode.cpp)
target_link_libraries(mtbt_encode PRIVATE nse_feed nse_warnings)

add_executable(mtbt_sender mtbt_sender.cpp)
target_link_libraries(mtbt_sender PRIVATE nse_net nse_warnings)

add_executable(mtbt_receiver mtbt_receiver.cpp)
target_link_libraries(mtbt_receiver PRIVATE nse_net nse_warnings)

add_executable(replay_bench replay_bench.cpp)
target_link_libraries(replay_bench PRIVATE nse_replay nse_timing nse_warnings)
