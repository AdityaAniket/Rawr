cmake_minimum_required(VERSION 3.22)
project(local_tone LANGUAGES CXX)

# Local tone mapping: exposure fusion as a regional gain applied in place to a
# scene-linear image before the tone curve (see include/local_tone/ExposureFusion.h).
if(ANDROID)
  find_library(VULKAN_LIB vulkan REQUIRED)
else()
  find_package(Vulkan REQUIRED)
  set(VULKAN_LIB Vulkan::Vulkan)
endif()
if(NOT GLSLC)
  find_program(GLSLC glslc REQUIRED)
endif()
if(NOT COMMAND embed_spirv)
  include(${CMAKE_CURRENT_LIST_DIR}/../vk_common/cmake/EmbedSpirv.cmake)
endif()
if(NOT TARGET rawr::vk_common)
  add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../vk_common ${CMAKE_CURRENT_BINARY_DIR}/vk_common)
endif()

set(LTM_GEN ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${LTM_GEN})
set(LTM_SHADERS ${CMAKE_CURRENT_LIST_DIR}/shaders)
set(LTM_HEADERS)
foreach(NAME fus_base fus_down fus_blend fus_lap fus_apply)
  embed_spirv(${NAME} ${LTM_SHADERS}/${NAME}.comp ${NAME}_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LTM_HEADERS
    FLAGS --target-env=vulkan1.1 -O -I${LTM_SHADERS} DEPENDS ${LTM_SHADERS}/fus_common.glsl)
endforeach()

add_library(local_tone STATIC src/ExposureFusion.cpp ${LTM_HEADERS})
add_library(rawr::local_tone ALIAS local_tone)
target_include_directories(local_tone PUBLIC include PRIVATE ${LTM_GEN})
target_link_libraries(local_tone PUBLIC rawr::vk_common ${VULKAN_LIB})
target_compile_features(local_tone PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(local_tone PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

option(LOCAL_TONE_BUILD_TESTS "Build the host Vulkan validation test" OFF)
if(LOCAL_TONE_BUILD_TESTS)
  add_executable(local_tone_vulkan_test tests/exposure_fusion_vulkan_test.cpp)
  target_include_directories(local_tone_vulkan_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../vk_common/testing)
  target_link_libraries(local_tone_vulkan_test PRIVATE rawr::local_tone)
endif()

# Dynamic Range stage: dehaze + local Laplacian (include/local_tone/Dehaze.h, LocalLaplacian.h), used by the
# app's look engine (viewfinder, video, stills).
set(LLF_HEADERS)
set(LLF_DEPS ${LTM_SHADERS}/llf_common.glsl ${LTM_SHADERS}/dhz_apply.glsl)
foreach(NAME dhz_down dhz_boxmm dhz_hist dhz_scan dhz_air dhz_airfin dhz_gf_ab dhz_gf_mean dhz_apply)
  embed_spirv(${NAME} ${LTM_SHADERS}/${NAME}.comp ${NAME}_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
    FLAGS --target-env=vulkan1.1 -O -I${LTM_SHADERS} DEPENDS ${LTM_SHADERS}/dhz_common.glsl ${LTM_SHADERS}/dhz_apply.glsl)
endforeach()
foreach(NAME llf_prep llf_prep_down llf_gdown llf_coef llf_apply_guided)
  embed_spirv(${NAME} ${LTM_SHADERS}/${NAME}.comp ${NAME}_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
    FLAGS --target-env=vulkan1.1 -O -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
endforeach()
foreach(NAME llf_remap0 llf_rdown llf_combine llf_apply)  # fp32 and fp16 remapped pyramids
  embed_spirv(${NAME} ${LTM_SHADERS}/${NAME}.comp ${NAME}_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
    FLAGS --target-env=vulkan1.1 -O -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
  embed_spirv(${NAME}_h ${LTM_SHADERS}/${NAME}.comp ${NAME}_h_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
    FLAGS --target-env=vulkan1.1 -O -DLLF_HALF -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
endforeach()
embed_spirv(llf_combine_base ${LTM_SHADERS}/llf_combine.comp llf_combine_base_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
  FLAGS --target-env=vulkan1.1 -O -DLLF_AT_BASE -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
embed_spirv(llf_combine_base_h ${LTM_SHADERS}/llf_combine.comp llf_combine_base_h_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
  FLAGS --target-env=vulkan1.1 -O -DLLF_AT_BASE -DLLF_HALF -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
# Reading level 0 (its own buffer): the first downsample, and the remap when the filter runs at full resolution.
embed_spirv(llf_gdown_b0 ${LTM_SHADERS}/llf_gdown.comp llf_gdown_b0_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
  FLAGS --target-env=vulkan1.1 -O -DLLF_BASE0 -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
embed_spirv(llf_remap0_b0 ${LTM_SHADERS}/llf_remap0.comp llf_remap0_b0_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
  FLAGS --target-env=vulkan1.1 -O -DLLF_BASE0 -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
embed_spirv(llf_remap0_b0_h ${LTM_SHADERS}/llf_remap0.comp llf_remap0_b0_h_spv OUTPUT_DIR ${LTM_GEN} HEADERS_VAR LLF_HEADERS
  FLAGS --target-env=vulkan1.1 -O -DLLF_BASE0 -DLLF_HALF -I${LTM_SHADERS} DEPENDS ${LLF_DEPS})
add_library(local_laplacian STATIC src/LocalLaplacian.cpp src/Dehaze.cpp ${LLF_HEADERS})
add_library(rawr::local_laplacian ALIAS local_laplacian)
target_include_directories(local_laplacian PUBLIC include PRIVATE ${LTM_GEN})
target_link_libraries(local_laplacian PUBLIC rawr::vk_common ${VULKAN_LIB})
target_compile_features(local_laplacian PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(local_laplacian PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
if(LOCAL_TONE_BUILD_TESTS)
  # Verification against reference gain / transmission files and the per-pass benchmark.
  add_executable(local_laplacian_vulkan_test tests/local_laplacian_vulkan_test.cpp)
  target_include_directories(local_laplacian_vulkan_test PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../vk_common/testing)
  target_link_libraries(local_laplacian_vulkan_test PRIVATE rawr::local_laplacian)
  add_executable(local_laplacian_sequence tests/local_laplacian_sequence.cpp)
  target_include_directories(local_laplacian_sequence PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../vk_common/testing)
  target_link_libraries(local_laplacian_sequence PRIVATE rawr::local_laplacian)
  add_executable(local_laplacian_bench tests/local_laplacian_bench.cpp)
  target_include_directories(local_laplacian_bench PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../vk_common/testing)
  target_link_libraries(local_laplacian_bench PRIVATE rawr::local_laplacian rawr::local_tone)
endif()
