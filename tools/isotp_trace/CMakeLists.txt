add_executable(isotp_trace main.c)
target_link_libraries(isotp_trace PRIVATE can_sim)
can_target_setup(isotp_trace)
