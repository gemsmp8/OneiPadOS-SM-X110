cmake_minimum_required(VERSION 3.22.1)
project(oneios_diag LANGUAGES CXX)
find_program(GLSLANG_VALIDATOR glslangValidator)
set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")
add_custom_command(OUTPUT "${GENERATED_DIR}/triangle_vert.h"
  COMMAND "${GLSLANG_VALIDATOR}" -V --vn triangle_vert_spv -o "${GENERATED_DIR}/triangle_vert.h" "${CMAKE_CURRENT_SOURCE_DIR}/triangle.vert"
  DEPENDS triangle.vert VERBATIM)
add_custom_command(OUTPUT "${GENERATED_DIR}/triangle_frag.h"
  COMMAND "${GLSLANG_VALIDATOR}" -V --vn triangle_frag_spv -o "${GENERATED_DIR}/triangle_frag.h" "${CMAKE_CURRENT_SOURCE_DIR}/triangle.frag"
  DEPENDS triangle.frag VERBATIM)
add_custom_command(OUTPUT "${GENERATED_DIR}/texture_vert.h"
  COMMAND "${GLSLANG_VALIDATOR}" -V --vn texture_vert_spv -o "${GENERATED_DIR}/texture_vert.h" "${CMAKE_CURRENT_SOURCE_DIR}/texture.vert"
  DEPENDS texture.vert VERBATIM)
add_custom_command(OUTPUT "${GENERATED_DIR}/texture_frag.h"
  COMMAND "${GLSLANG_VALIDATOR}" -V --vn texture_frag_spv -o "${GENERATED_DIR}/texture_frag.h" "${CMAKE_CURRENT_SOURCE_DIR}/texture.frag"
  DEPENDS texture.frag VERBATIM)
if(NOT GLSLANG_VALIDATOR)
  message(FATAL_ERROR "glslangValidator is required to compile the Vulkan diagnostic shaders. Install glslang-tools.")
endif()
add_custom_target(oneios_shaders DEPENDS "${GENERATED_DIR}/triangle_vert.h" "${GENERATED_DIR}/triangle_frag.h" "${GENERATED_DIR}/texture_vert.h" "${GENERATED_DIR}/texture_frag.h")
add_library(oneios_diag SHARED diagnostics.cpp)
add_dependencies(oneios_diag oneios_shaders)
target_include_directories(oneios_diag PRIVATE "${GENERATED_DIR}")
find_library(android-lib android REQUIRED)
find_library(log-lib log REQUIRED)
find_library(vulkan-lib vulkan REQUIRED)
target_link_libraries(oneios_diag PRIVATE ${android-lib} ${log-lib} ${vulkan-lib})
