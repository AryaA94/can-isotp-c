# Unity v2.6.0 (MIT), vendored unmodified. See LICENSE.txt in this folder.
add_library(unity STATIC unity.c)
target_include_directories(unity PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Unity compiles out double assertions unless this is defined.
target_compile_definitions(unity PUBLIC UNITY_INCLUDE_DOUBLE)
# Keep sanitizer flags consistent with the rest of the build; no strict warnings.
if(CAN_SANITIZE)
  target_compile_options(unity PRIVATE -fsanitize=address,undefined)
  target_link_options(unity PRIVATE -fsanitize=address,undefined)
endif()
