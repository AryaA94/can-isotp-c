add_executable(isotp_peer main.c)
target_link_libraries(isotp_peer PRIVATE can)
can_target_setup(isotp_peer)
