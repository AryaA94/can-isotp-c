# Runs candecode --csv and compares its output byte-for-byte with a golden file.
# Usage: cmake -DCANDECODE=... -DDBC=... -DLOG=... -DGOLDEN=... -DOUT=... -P run_golden.cmake
execute_process(COMMAND ${CANDECODE} --csv ${DBC} ${LOG}
                OUTPUT_FILE ${OUT} RESULT_VARIABLE rc ERROR_QUIET)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "candecode exited with ${rc}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${OUT} ${GOLDEN} RESULT_VARIABLE diff)
if(NOT diff EQUAL 0)
  message(FATAL_ERROR "candecode output differs from golden file ${GOLDEN}")
endif()
