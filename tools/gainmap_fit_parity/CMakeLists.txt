cmake_minimum_required(VERSION 3.22)
project(gainmap_fit_parity LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Vulkan REQUIRED)
find_program(GLSLC glslc REQUIRED)

set(RAW_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/cpp")
set(VK_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/../../native/vk_common")
set(GAINMAP_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../native/gainmap/include")

include("${VK_COMMON}/cmake/EmbedSpirv.cmake")
set(EMBED_SPIRV_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/gen")
file(MAKE_DIRECTORY "${EMBED_SPIRV_OUTPUT_DIR}")
# Same optimized module the app embeds (EMBED_FLAGS_gainmap_fit: -O).
embed_spirv(gainmap_fit "${RAW_CPP}/develop/render/shaders/gainmap_fit.comp" gainmap_fit_spv FLAGS -O)

add_executable(gainmap_fit_parity
    main.cpp
    "${RAW_CPP}/develop/render/GainMapFitStage.cpp"
    "${gainmap_fit_HDR}"
)
target_include_directories(gainmap_fit_parity PRIVATE
    "${RAW_CPP}"
    "${GAINMAP_INCLUDE}"
    "${VK_COMMON}/include"
    "${VK_COMMON}/testing"
    "${EMBED_SPIRV_OUTPUT_DIR}"
)
target_compile_options(gainmap_fit_parity PRIVATE -O2 -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(gainmap_fit_parity PRIVATE Vulkan::Vulkan)
enable_testing()
add_test(NAME gainmap_fit_parity COMMAND gainmap_fit_parity)
