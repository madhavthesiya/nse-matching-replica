# One library per module (plan section 6). Each links nse_warnings privately (strict
# warnings for our code only) and nse_options publicly (NSE_INVARIANTS and friends).

# core: value types shared by everything. Header-only for now.
add_library(nse_core INTERFACE)
target_include_directories(nse_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_core INTERFACE nse_options)

# matching: the order book, its reference model, and the event recorder.
add_library(nse_matching
  matching/event_recorder.cpp
  matching/order_book.cpp
  matching/reference_book.cpp)
target_include_directories(nse_matching PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_matching PUBLIC nse_core PRIVATE nse_warnings)

# nse: NSE layout v1.11 parsers and writers, the day loader, the bhavcopy reader.
add_library(nse_data
  nse/parse.cpp
  nse/day.cpp)
target_include_directories(nse_data PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_data PUBLIC nse_core PRIVATE nse_warnings)

# testkit: random command generator and differential tester (tests and apps only).
add_library(nse_testkit
  testkit/order_generator.cpp
  testkit/differential.cpp)
target_include_directories(nse_testkit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_testkit PUBLIC nse_matching PRIVATE nse_warnings)

# auction: the pre-open call auction (equilibrium price and allocation).
add_library(nse_auction
  auction/auction.cpp)
target_include_directories(nse_auction PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_auction PUBLIC nse_core PRIVATE nse_warnings)

# replay: drives the order books from the NSE day (Modes O and A; Mode M later).
add_library(nse_replay
  replay/oracle.cpp
  replay/auction_replay.cpp
  replay/matching_replay.cpp
  replay/report.cpp
  replay/engine_log.cpp)
target_include_directories(nse_replay PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_replay PUBLIC nse_matching nse_data nse_auction PRIVATE nse_warnings)

# mtbt: NSE's tick-by-tick feed format (Stage 4): encoder, decoder, contract master file.
add_library(nse_mtbt
  mtbt/codec.cpp
  mtbt/master.cpp)
target_include_directories(nse_mtbt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_mtbt PUBLIC nse_core PRIVATE nse_warnings)

# feed: the receiver's book (BookBuilder) and the engine-run -> MTBT feed builder (Stage 4).
add_library(nse_feed
  feed/book_builder.cpp
  feed/feed_builder.cpp)
target_include_directories(nse_feed PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_feed PUBLIC nse_mtbt nse_matching nse_replay PRIVATE nse_warnings)

# net: the UDP feed (Stage 4): sockets, sequencer, faults, pacing, sender and receiver.
add_library(nse_net
  net/udp.cpp
  net/sequencer.cpp
  net/faults.cpp
  net/pacer.cpp
  net/feed_file.cpp
  net/send_times.cpp
  net/sender.cpp
  net/snapshot_store.cpp
  net/recovery_server.cpp
  net/recovery_client.cpp
  net/socket_reader.cpp
  net/receiver.cpp
  net/verify.cpp)
target_include_directories(nse_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_net PUBLIC nse_mtbt nse_feed PRIVATE nse_warnings)

# Stage 3 measuring tools. Linking this replaces the program's global operator new/delete
# (timing/alloc_counter.hpp).
add_library(nse_timing
  timing/tsc.cpp
  timing/alloc_counter.cpp)
target_include_directories(nse_timing PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nse_timing PRIVATE nse_warnings)
