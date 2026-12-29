cmake_minimum_required(VERSION 3.20)
project(TonemapEngine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Production builds are warning-clean by contract. Keep these flags PRIVATE so
# TonemapEngine does not impose warning policy on applications that consume it.
option(TONEMAP_WARNINGS_AS_ERRORS "Treat TonemapEngine project warnings as errors" ON)
option(TONEMAP_BUILD_TESTS "Build TonemapEngine validation executables" ON)
function(tonemap_enable_project_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(TONEMAP_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(TONEMAP_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Look engine colour tools (darktable ports) and the LUT bake. Built without -ffast-math (NaN handling).
set(TONEMAP_LOOK_SOURCES
    src/look/ColorBalanceRgb.cpp
    src/look/ColorEqualizer.cpp
    src/look/GamutLimit.cpp
    src/look/GradingCurves.cpp
    src/look/LookBake.cpp
    src/look/LookTonemap.cpp
    src/tonemappers/BaseCurve.cpp
    src/tonemappers/FilmicRgb.cpp
    src/tonemappers/ProfileCurve.cpp
    src/tonemappers/ScreenFit.cpp
    src/tonemappers/Sigmoid.cpp)
# The look tables are baked on the CPU (65^3 nodes): more than 2x slower at -O0, so device Debug builds optimize them too.
set_source_files_properties(${TONEMAP_LOOK_SOURCES} PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O2>")

add_library(tonemap_math INTERFACE)
target_include_directories(tonemap_math INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
add_library(TonemapEngine::Math ALIAS tonemap_math)
set_target_properties(tonemap_math PROPERTIES EXPORT_NAME Math)

if(TONEMAP_BUILD_TESTS)
    add_executable(tonemap_math_test tests/test_math.cpp)
    add_executable(tonemap_lut_core_test tests/test_lut_core.cpp)
    target_sources(tonemap_lut_core_test PRIVATE src/color/ColorSpace.cpp src/lut/Lut3D.cpp src/lut/LutChain.cpp src/lut/LutGpuPayload.cpp)
    target_include_directories(tonemap_lut_core_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    tonemap_enable_project_warnings(tonemap_lut_core_test)
    target_sources(tonemap_math_test PRIVATE src/color/ColorSpace.cpp src/lut/Lut3D.cpp src/lut/LutChain.cpp src/lut/LutGpuPayload.cpp)
    target_include_directories(tonemap_math_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(tonemap_math_test PRIVATE tonemap_math)
    tonemap_enable_project_warnings(tonemap_math_test)

    set(TONEMAP_LUT_CORE_SOURCES src/color/ColorSpace.cpp src/lut/Lut3D.cpp src/lut/LutChain.cpp src/lut/LutGpuPayload.cpp)
    add_executable(tonemap_look_cb_gl_test tests/look/test_colorbalance_gamutlimit.cpp ${TONEMAP_LOOK_SOURCES} ${TONEMAP_LUT_CORE_SOURCES})
    target_compile_definitions(tonemap_look_cb_gl_test PRIVATE
        TONEMAP_LOOK_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/look_fixtures/cb_gl.txt")
    add_executable(tonemap_look_ce_cv_test tests/look/test_colorequal_curves.cpp ${TONEMAP_LOOK_SOURCES} ${TONEMAP_LUT_CORE_SOURCES})
    target_compile_definitions(tonemap_look_ce_cv_test PRIVATE
        TONEMAP_LOOK_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/look_fixtures")
    add_executable(tonemap_look_bake_test tests/look/test_look_bake.cpp ${TONEMAP_LOOK_SOURCES} ${TONEMAP_LUT_CORE_SOURCES})
    target_compile_definitions(tonemap_look_bake_test PRIVATE
        TONEMAP_NTRL_CUBE="${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/cpp/tonemap/luts/rawr_ntrl.cube")
    foreach(t tonemap_look_cb_gl_test tonemap_look_ce_cv_test tonemap_look_bake_test)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        tonemap_enable_project_warnings(${t})
    endforeach()
endif()

option(TONEMAP_BUILD_VULKAN "Build Vulkan backend and GPU validation runner" ON)
if(TONEMAP_BUILD_VULKAN)
    if(ANDROID)
        add_library(tonemap_engine STATIC
            src/TonemapEngine.cpp
            src/color/ColorSpace.cpp
            src/lut/Lut3D.cpp
            src/lut/LutChain.cpp
            src/lut/LutGpuPayload.cpp
            ${TONEMAP_LOOK_SOURCES})
        target_include_directories(tonemap_engine PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
        target_link_libraries(tonemap_engine PUBLIC vulkan)
        tonemap_enable_project_warnings(tonemap_engine)
    else()
        find_package(Vulkan QUIET)
        if(Vulkan_FOUND)
            add_library(tonemap_engine STATIC
            src/TonemapEngine.cpp
            src/color/ColorSpace.cpp
            src/lut/Lut3D.cpp
            src/lut/LutChain.cpp
            src/lut/LutGpuPayload.cpp
            ${TONEMAP_LOOK_SOURCES})
            target_include_directories(tonemap_engine PUBLIC
                $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
            target_link_libraries(tonemap_engine PUBLIC Vulkan::Vulkan)
            tonemap_enable_project_warnings(tonemap_engine)
        else()
            message(STATUS "Vulkan SDK not found: Vulkan backend will not be built")
        endif()
    endif()

    if(TARGET tonemap_engine)
        add_library(TonemapEngine::Vulkan ALIAS tonemap_engine)
        set_target_properties(tonemap_engine PROPERTIES OUTPUT_NAME tonemap_engine EXPORT_NAME Vulkan)
        if(TONEMAP_BUILD_TESTS)
            add_executable(tonemap_vulkan_test tests/vulkan_runner.cpp)
            target_link_libraries(tonemap_vulkan_test PRIVATE tonemap_engine)
            tonemap_enable_project_warnings(tonemap_vulkan_test)

            # Look engine GPU tests: SPIR-V is compiled here, the tests take it plus the NTRL cube as arguments.
            find_program(TONEMAP_GLSLC glslc)
            if(TONEMAP_GLSLC)
                set(_look_spv ${CMAKE_CURRENT_BINARY_DIR}/look_stage_test.spv)
                set(_tonemap_f32_spv ${CMAKE_CURRENT_BINARY_DIR}/tonemap_f32.spv)
                set(_tonemappers_spv ${CMAKE_CURRENT_BINARY_DIR}/tonemappers_test.spv)
                file(GLOB _tonemap_glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*.glsl ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*/*.glsl)
                add_custom_command(OUTPUT ${_look_spv}
                    COMMAND ${TONEMAP_GLSLC} --target-env=vulkan1.1 -O
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/look/look_stage_test.comp -o ${_look_spv}
                    DEPENDS tests/look/look_stage_test.comp ${_tonemap_glsl} VERBATIM)
                add_custom_command(OUTPUT ${_tonemap_f32_spv}
                    COMMAND ${TONEMAP_GLSLC} --target-env=vulkan1.1 -O -DRAWR_TONEMAP_RENDER_PATH=1
                            -DRAWR_TONEMAP_OUTPUT_RGBA32F=1 -I${CMAKE_CURRENT_SOURCE_DIR}/shaders
                            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/tonemap.comp -o ${_tonemap_f32_spv}
                    DEPENDS shaders/tonemap.comp ${_tonemap_glsl} VERBATIM)
                add_custom_command(OUTPUT ${_tonemappers_spv}
                    COMMAND ${TONEMAP_GLSLC} --target-env=vulkan1.1 -O
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tonemappers/tonemappers_test.comp -o ${_tonemappers_spv}
                    DEPENDS tests/tonemappers/tonemappers_test.comp ${_tonemap_glsl} VERBATIM)
                set(_tonemappers_bench_spv ${CMAKE_CURRENT_BINARY_DIR}/tonemappers_bench.spv)
                add_custom_command(OUTPUT ${_tonemappers_bench_spv}
                    COMMAND ${TONEMAP_GLSLC} --target-env=vulkan1.1 -O
                            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tonemappers/tonemappers_bench.comp -o ${_tonemappers_bench_spv}
                    DEPENDS tests/tonemappers/tonemappers_bench.comp ${_tonemap_glsl} VERBATIM)
                add_custom_target(tonemap_look_gpu_spv DEPENDS ${_look_spv} ${_tonemap_f32_spv} ${_tonemappers_spv}
                                                               ${_tonemappers_bench_spv})
                add_executable(tonemap_look_stage_gpu_test tests/look/test_look_stage_gpu.cpp)
                add_executable(tonemap_look_engine_gpu_test tests/look/test_look_engine_gpu.cpp)
                add_executable(tonemap_tonemappers_gpu_test tests/tonemappers/test_tonemappers_gpu.cpp)
                add_executable(tonemap_tonemappers_bench tests/tonemappers/bench_tonemappers.cpp)
                foreach(t tonemap_look_stage_gpu_test tonemap_look_engine_gpu_test tonemap_tonemappers_gpu_test
                          tonemap_tonemappers_bench)
                    target_link_libraries(${t} PRIVATE tonemap_engine)
                    add_dependencies(${t} tonemap_look_gpu_spv)
                    tonemap_enable_project_warnings(${t})
                endforeach()
            endif()
        endif()
    endif()
endif()

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS tonemap_math
    EXPORT TonemapEngineTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(TARGET tonemap_engine)
    install(TARGETS tonemap_engine
        EXPORT TonemapEngineTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(EXPORT TonemapEngineTargets
    FILE TonemapEngineTargets.cmake
    NAMESPACE TonemapEngine::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TonemapEngine)

configure_package_config_file(
    cmake/TonemapEngineConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/TonemapEngineConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TonemapEngine)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/TonemapEngineConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/TonemapEngineConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/TonemapEngineConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/TonemapEngine)
