# Libraries are added here as they are written, one per module (see plan section 6):
#   core/  matching/  nse/  replay/  compare/  util/
# Each library links nse_warnings and nse_options, for example:
#
#   add_library(nse_core core/book.cpp)
#   target_include_directories(nse_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
#   target_link_libraries(nse_core PRIVATE nse_warnings PUBLIC nse_options)
