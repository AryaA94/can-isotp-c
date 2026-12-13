add_executable(cansignal main.c)
target_link_libraries(cansignal PRIVATE can)
can_target_setup(cansignal)
