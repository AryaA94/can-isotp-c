# libFuzzer targets. Requires clang:
#   cmake -S . -B build-fuzz -DCMAKE_C_COMPILER=clang -DCAN_BUILD_FUZZERS=ON -DCAN_BUILD_TESTS=OFF
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "CAN_BUILD_FUZZERS needs clang (libFuzzer)")
endif()

foreach(name fuzz_signal fuzz_dbc fuzz_log)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE candecode_core)
  # Library code is built with -fsanitize=fuzzer-no-link (see top-level CMakeLists);
  # the harness itself links the libFuzzer main.
  target_compile_options(${name} PRIVATE -fsanitize=fuzzer-no-link)
  target_link_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined)
endforeach()

# ISO-TP / UDS targets link libcan and the loopback bus header from sim/.
foreach(name fuzz_isotp fuzz_isotp_bus)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE can_sim)
  target_compile_options(${name} PRIVATE -fsanitize=fuzzer-no-link)
  target_link_options(${name} PRIVATE -fsanitize=fuzzer,address,undefined)
endforeach()
