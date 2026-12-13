# Cross-build of libcan for ARM Cortex-M4 plus a self-test that runs under QEMU.
#
#   cmake -S embedded -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=embedded/arm-none-eabi.cmake
#   cmake --build build-arm && ctest --test-dir build-arm --output-on-failure
#
# Not part of the host build: the root CMakeLists.txt does not include this directory.
cmake_minimum_required(VERSION 3.16)
project(libcan_cortexm LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE MinSizeRel) # -Os -DNDEBUG
endif()

# Cortex-M4 core, Thumb-2. Soft-float ABI: the M4's FPU is single precision only and
# libcan's signal maths uses double, so doubles are software either way; soft-float also
# keeps the startup code free of FPU enable steps.
set(CORTEXM_FLAGS -mcpu=cortex-m4 -mthumb -mfloat-abi=soft)
set(CAN_WARN_FLAGS
  -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
  -Wstrict-prototypes -Wmissing-prototypes -Wcast-qual -Wundef
  -Wdouble-promotion -Wswitch-enum -Wformat=2 -Werror)
set(CAN_CODE_FLAGS -ffp-contract=off -ffunction-sections -fdata-sections -fstack-usage)

set(LIBCAN_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../libcan)
add_library(can_arm STATIC
  ${LIBCAN_DIR}/src/can.c ${LIBCAN_DIR}/src/isotp.c ${LIBCAN_DIR}/src/uds.c)
target_include_directories(can_arm PUBLIC ${LIBCAN_DIR}/include)
target_compile_options(can_arm PRIVATE ${CORTEXM_FLAGS} ${CAN_WARN_FLAGS} ${CAN_CODE_FLAGS})

add_executable(selftest.elf selftest.c startup.c semihost.c)
target_link_libraries(selftest.elf PRIVATE can_arm m)
target_compile_options(selftest.elf PRIVATE ${CORTEXM_FLAGS} ${CAN_WARN_FLAGS} ${CAN_CODE_FLAGS})
target_link_options(selftest.elf PRIVATE ${CORTEXM_FLAGS} -nostartfiles
  --specs=nano.specs --specs=nosys.specs -T ${CMAKE_CURRENT_SOURCE_DIR}/link.ld
  -Wl,--gc-sections -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/selftest.map)
set_target_properties(selftest.elf PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/link.ld)

enable_testing()
add_test(NAME cortexm_selftest_qemu
  COMMAND qemu-system-arm -M mps2-an386 -cpu cortex-m4 -nographic
          -semihosting-config enable=on,target=native -kernel $<TARGET_FILE:selftest.elf>)
# Passes only if QEMU exits 0 (the program's return value, via semihosting) and no line
# says FAIL or FAULT.
set_tests_properties(cortexm_selftest_qemu PROPERTIES
  TIMEOUT 30 FAIL_REGULAR_EXPRESSION "FAIL;FAULT")
