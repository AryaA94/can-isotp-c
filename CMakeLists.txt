cmake_minimum_required(VERSION 3.16)
project(can_signal_decoder VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CAN_BUILD_TESTS "Build unit tests" ON)
option(CAN_BUILD_TOOLS "Build host tools (candecode)" ON)
option(CAN_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(CAN_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(CAN_BUILD_FUZZERS "Build libFuzzer targets (clang only)" OFF)
option(CAN_COVERAGE "Instrument first-party code with gcov (gcc only; see scripts/coverage.sh)" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug)
endif()

# Strict warnings for first-party code (not applied to third_party).
set(CAN_WARN_FLAGS
  -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
  -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wundef
  -Wdouble-promotion -Wswitch-enum -Wformat=2)
if(CAN_WARNINGS_AS_ERRORS)
  list(APPEND CAN_WARN_FLAGS -Werror)
endif()

# -ffp-contract=off: no fused multiply-add, so raw*factor+offset is evaluated
# as two IEEE-754 double operations (the same as the Python reference).
set(CAN_COMMON_FLAGS -ffp-contract=off)

if(CAN_BUILD_FUZZERS)
  set(CAN_SANITIZE ON)
  list(APPEND CAN_COMMON_FLAGS -fsanitize=fuzzer-no-link)
endif()

if(CAN_COVERAGE)
  if(CAN_SANITIZE OR CAN_BUILD_FUZZERS)
    message(FATAL_ERROR "CAN_COVERAGE cannot be combined with CAN_SANITIZE or CAN_BUILD_FUZZERS")
  endif()
  if(NOT CMAKE_C_COMPILER_ID STREQUAL "GNU")
    message(FATAL_ERROR "CAN_COVERAGE needs gcc (gcov data files); found ${CMAKE_C_COMPILER_ID}")
  endif()
  list(APPEND CAN_COMMON_FLAGS --coverage -O0)
endif()

if(CAN_SANITIZE)
  list(APPEND CAN_COMMON_FLAGS -fsanitize=address,undefined
       -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
endif()

function(can_target_setup tgt)
  target_compile_options(${tgt} PRIVATE ${CAN_WARN_FLAGS} ${CAN_COMMON_FLAGS})
  if(CAN_SANITIZE)
    target_link_options(${tgt} PRIVATE -fsanitize=address,undefined)
  endif()
  if(CAN_COVERAGE)
    target_link_options(${tgt} PRIVATE --coverage)
  endif()
endfunction()

add_subdirectory(libcan)
add_subdirectory(sim)

# The fuzzers link the host-tool parsers, so tools are built whenever fuzzing.
if(CAN_BUILD_TOOLS OR CAN_BUILD_FUZZERS)
  add_subdirectory(tools/candecode)
endif()
if(CAN_BUILD_TOOLS)
  add_subdirectory(tools/cansignal)
  add_subdirectory(tools/isotp_trace)
  add_subdirectory(tools/isotp_peer)
endif()

if(CAN_BUILD_FUZZERS)
  add_subdirectory(fuzz)
endif()

if(CAN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(third_party/unity)
  add_subdirectory(tests)
endif()
