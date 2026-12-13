# Parsers shared by the CLI, the unit tests and the fuzzers.
add_library(candecode_core STATIC dbc.c logfile.c)
target_include_directories(candecode_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(candecode_core PUBLIC can)
can_target_setup(candecode_core)

add_executable(candecode main.c)
target_link_libraries(candecode PRIVATE candecode_core)
can_target_setup(candecode)
