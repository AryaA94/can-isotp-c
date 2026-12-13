add_library(can STATIC src/can.c src/isotp.c src/uds.c)
target_include_directories(can PUBLIC include)
target_link_libraries(can PUBLIC m)
can_target_setup(can)
