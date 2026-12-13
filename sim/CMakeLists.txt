# Header-only simulation helpers (loopback bus) for tests and demo tools.
add_library(can_sim INTERFACE)
target_include_directories(can_sim INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(can_sim INTERFACE can)
