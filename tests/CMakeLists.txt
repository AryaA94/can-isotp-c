function(can_add_test name)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE can unity)
  can_target_setup(${name})
  add_test(NAME ${name} COMMAND ${name})
endfunction()

can_add_test(test_status)
can_add_test(test_intel)
can_add_test(test_motorola)
can_add_test(test_errors)
can_add_test(test_layout)

# ISO-TP tests run on the loopback bus from sim/.
can_add_test(test_isotp)
target_link_libraries(test_isotp PRIVATE can_sim)

# Simulated UDS ECU (service 0x22) on the same loopback bus.
can_add_test(test_uds)
target_link_libraries(test_uds PRIVATE can_sim)

# Parser tests link the host-tool parsers (candecode_core).
foreach(name test_dbc test_log)
  add_executable(${name} ${name}.c)
  target_link_libraries(${name} PRIVATE candecode_core unity)
  can_target_setup(${name})
  add_test(NAME ${name} COMMAND ${name})
endforeach()

# cansignal CLI: a Motorola decode with a known answer, and an error path (exit status 1).
if(CAN_BUILD_TOOLS)
  add_test(NAME cansignal_motorola_decode
           COMMAND cansignal decode --start 11 --len 12 --order motorola --data 00FABC0000000000)
  set_tests_properties(cansignal_motorola_decode PROPERTIES
                       PASS_REGULAR_EXPRESSION "\"raw\":2748,")
  add_test(NAME cansignal_short_frame_is_an_error
           COMMAND cansignal decode --start 8 --len 16 --order intel --data 01)
  set_tests_properties(cansignal_short_frame_is_an_error PROPERTIES WILL_FAIL TRUE)
endif()

# isotp_trace: the UDS 0x22 exchange of the README. Expected frame counts follow from the
# protocol: a 20-byte reply is one first frame + two consecutive frames (6 + 7 + 7 bytes).
if(CAN_BUILD_TOOLS)
  add_test(NAME isotp_trace_vin_read COMMAND isotp_trace)
  set_tests_properties(isotp_trace_vin_read PROPERTIES PASS_REGULAR_EXPRESSION
    "FF: first frame, message length 20.*CF: consecutive frame, sequence number 2.*positive response.*frames on the bus: 5;")
  add_test(NAME isotp_trace_unknown_did COMMAND isotp_trace --request 221235)
  set_tests_properties(isotp_trace_unknown_did PROPERTIES PASS_REGULAR_EXPRESSION
    "NRC 0x31 \\(requestOutOfRange\\).*frames on the bus: 2;")
  add_test(NAME isotp_trace_json COMMAND isotp_trace --request 22F186 --json)
  set_tests_properties(isotp_trace_json PROPERTIES PASS_REGULAR_EXPRESSION
    "\"response\":\"62F18601\",\"response_len\":4,\"positive\":true")
  # CAN FD, 64-byte frames: the 20-byte VIN reply fits one frame (2 frames: request + reply, escape header);
  # the 303-byte reply is an FF holding 62 bytes + 4 CFs of 63 (62 + 4*63 = 314 >= 303), 7 frames in all.
  add_test(NAME isotp_trace_fd_single_frame COMMAND isotp_trace --dl 64)
  set_tests_properties(isotp_trace_fd_single_frame PROPERTIES PASS_REGULAR_EXPRESSION
    "single frame \\(CAN FD\\), 20 data bytes.*frames on the bus: 2;")
  add_test(NAME isotp_trace_fd_multi_frame COMMAND isotp_trace --request 221234 --dl 64)
  set_tests_properties(isotp_trace_fd_multi_frame PROPERTIES PASS_REGULAR_EXPRESSION
    "first frame, message length 303.*sequence number 4.*frames on the bus: 7;")
  add_test(NAME isotp_trace_rejects_illegal_frame_size COMMAND isotp_trace --dl 10)
  set_tests_properties(isotp_trace_rejects_illegal_frame_size PROPERTIES WILL_FAIL TRUE)
  add_test(NAME isotp_trace_rejects_half_a_byte COMMAND isotp_trace --request 22F)
  set_tests_properties(isotp_trace_rejects_half_a_byte PROPERTIES WILL_FAIL TRUE)
  add_test(NAME isotp_trace_rejects_reserved_stmin COMMAND isotp_trace --stmin 200)
  set_tests_properties(isotp_trace_rejects_reserved_stmin PROPERTIES WILL_FAIL TRUE)
endif()

# Golden test: candecode output vs a committed CSV that was produced by cantools.
# Needs no Python at test time.
if(CAN_BUILD_TOOLS)
  add_test(NAME candecode_golden
           COMMAND ${CMAKE_COMMAND}
             -DCANDECODE=$<TARGET_FILE:candecode>
             -DDBC=${CMAKE_SOURCE_DIR}/examples/sample.dbc
             -DLOG=${CMAKE_SOURCE_DIR}/examples/sample.log
             -DGOLDEN=${CMAKE_SOURCE_DIR}/examples/sample.golden.csv
             -DOUT=${CMAKE_BINARY_DIR}/sample.out.csv
             -P ${CMAKE_CURRENT_SOURCE_DIR}/run_golden.cmake)
endif()

# Cross-check against cantools (needs Python + `pip install -r requirements.txt`).
find_package(Python3 COMPONENTS Interpreter)
set(CAN_HAVE_CANTOOLS OFF)
if(Python3_FOUND)
  execute_process(COMMAND ${Python3_EXECUTABLE} -c "import cantools"
                  RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
  if(_rc EQUAL 0)
    set(CAN_HAVE_CANTOOLS ON)
  endif()
endif()

if(CAN_HAVE_CANTOOLS)
  set(VEC_DIR ${CMAKE_BINARY_DIR}/vectors)
  file(MAKE_DIRECTORY ${VEC_DIR})
  add_executable(crosscheck_vectors crosscheck_vectors.c)
  target_link_libraries(crosscheck_vectors PRIVATE can)
  can_target_setup(crosscheck_vectors)

  add_test(NAME core_constraints
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_core_constraints.py)

  add_test(NAME gen_signal_vectors
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/gen_vectors.py
                   --seed 1 --out ${VEC_DIR}/signals.txt)
  set_tests_properties(gen_signal_vectors PROPERTIES FIXTURES_SETUP signal_vectors)

  add_test(NAME crosscheck_signals
           COMMAND crosscheck_vectors ${VEC_DIR}/signals.txt)
  set_tests_properties(crosscheck_signals PROPERTIES FIXTURES_REQUIRED signal_vectors)
  # Live comparison with cantools on the sample files and on random synthetic inputs.
  add_test(NAME candecode_vs_cantools_sample
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/golden_candecode.py
                   --candecode $<TARGET_FILE:candecode>
                   --dbc ${CMAKE_SOURCE_DIR}/examples/sample.dbc
                   --log ${CMAKE_SOURCE_DIR}/examples/sample.log
                   --golden ${CMAKE_SOURCE_DIR}/examples/sample.golden.csv)
  add_test(NAME candecode_vs_cantools_random
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/golden_candecode.py
                   --candecode $<TARGET_FILE:candecode> --random 200 --seed 1)
else()
  message(WARNING "cantools not found: skipping cross-check tests "
                  "(pip install -r requirements.txt)")
endif()

# ISO-TP cross-check against python-can-isotp (an independent implementation).
set(CAN_HAVE_ISOTP_REF OFF)
if(Python3_FOUND AND CAN_BUILD_TOOLS)
  execute_process(COMMAND ${Python3_EXECUTABLE} -c "import isotp"
                  RESULT_VARIABLE _rc2 OUTPUT_QUIET ERROR_QUIET)
  if(_rc2 EQUAL 0)
    set(CAN_HAVE_ISOTP_REF ON)
  endif()
endif()
if(CAN_HAVE_ISOTP_REF)
  add_test(NAME isotp_vs_python_can_isotp
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/crosscheck_isotp.py
                   --peer $<TARGET_FILE:isotp_peer> --quick)
  set_tests_properties(isotp_vs_python_can_isotp PROPERTIES
                       PASS_REGULAR_EXPRESSION "mismatches: 0")
else()
  message(WARNING "can-isotp not found: skipping the ISO-TP cross-check "
                  "(pip install -r requirements.txt)")
endif()
