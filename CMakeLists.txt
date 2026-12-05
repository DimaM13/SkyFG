cmake_minimum_required(VERSION 3.20)
project(skyfg VERSION 1.0.4 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_definitions(-DVK_NO_PROTOTYPES)

option(SKYFG_BUILD_TESTS "Build SkyFG native GPU & unit test executable" ON)

# Prefer VULKAN_SDK when set, otherwise use bundled Khronos Vulkan headers (Apache-2.0)
set(VULKAN_INCLUDE_DIR "" CACHE PATH "Path to Vulkan headers directory containing vulkan/vulkan.h")
if(NOT VULKAN_INCLUDE_DIR)
    if(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vulkan.h")
        set(VULKAN_INCLUDE_DIR "$ENV{VULKAN_SDK}/Include")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/vulkan-headers/vulkan/vulkan.h")
        set(VULKAN_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/vulkan-headers")
    else()
        find_package(Vulkan REQUIRED)
        set(VULKAN_INCLUDE_DIR "${Vulkan_INCLUDE_DIRS}")
    endif()
endif()
message(STATUS "SkyFG v${PROJECT_VERSION} — Vulkan headers: ${VULKAN_INCLUDE_DIR}")

find_package(Threads REQUIRED)

# 1. Core library (Zero-Copy RGBA/HDR SkyFrame Vulkan Engine + ConfigStore + FramePacer)
add_library(skyfg_core STATIC
    core/src/skyfg_config.cpp
    core/src/skyfg_pacer.cpp
    core/src/skyfg_engine.cpp
)
target_include_directories(skyfg_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/core/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/core/generated"
    "${VULKAN_INCLUDE_DIR}"
)
set_target_properties(skyfg_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(skyfg_core PRIVATE /O2 /EHsc)
else()
    target_compile_options(skyfg_core PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
endif()

# 2. Implicit Vulkan WSI Layer (libVkLayer_skyfg.so on Linux / VkLayer_skyfg.dll on Windows)
add_library(VkLayer_skyfg SHARED
    layer/src/entrypoint.cpp
    layer/src/swapchain_ctx.cpp
)
target_include_directories(VkLayer_skyfg PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/layer/include"
    "${VULKAN_INCLUDE_DIR}"
)
target_link_libraries(VkLayer_skyfg PRIVATE skyfg_core Threads::Threads)

if(WIN32)
    set_target_properties(VkLayer_skyfg PROPERTIES
        PREFIX ""
        OUTPUT_NAME "VkLayer_skyfg"
    )
    set(SKYFG_LAYER_LIB_PATH ".\\\\VkLayer_skyfg.dll")
    if(NOT MSVC)
        target_link_options(VkLayer_skyfg PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--kill-at)
    endif()
else()
    set_target_properties(VkLayer_skyfg PROPERTIES
        PREFIX "lib"
        OUTPUT_NAME "VkLayer_skyfg"
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    set(SKYFG_LAYER_LIB_PATH "libVkLayer_skyfg.so")
    target_link_options(VkLayer_skyfg PRIVATE -Wl,--exclude-libs,ALL)
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/layer/VkLayer_skyfg.json.in"
    "${CMAKE_CURRENT_BINARY_DIR}/VkLayer_skyfg.json"
    @ONLY
)

# 3. Native Live Vulkan GPU + Pacer + Config + Layer ABI Test Suite
if(SKYFG_BUILD_TESTS)
    if(WIN32)
        set(VOLK_STATIC_DEFINES "VK_USE_PLATFORM_WIN32_KHR" CACHE STRING "" FORCE)
    endif()
    set(VOLK_PULL_IN_VULKAN OFF CACHE BOOL "" FORCE)
    set(VOLK_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(thirdparty/volk "${CMAKE_CURRENT_BINARY_DIR}/volk" EXCLUDE_FROM_ALL)
    target_include_directories(volk PUBLIC "${VULKAN_INCLUDE_DIR}")

    add_executable(skyfg_gpu_test tests/test_skyfg_gpu.cpp)
    target_link_libraries(skyfg_gpu_test PRIVATE skyfg_core volk Threads::Threads)
    if(NOT MSVC AND WIN32)
        target_link_options(skyfg_gpu_test PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()
