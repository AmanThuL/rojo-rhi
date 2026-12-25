# The starter's CMake build, written as a project outside RojoRHI writes its own: RojoRHI sits in RojoRHI/, a
# submodule of this project, and is added with add_subdirectory.
cmake_minimum_required(VERSION 3.22.4)
project(Starter LANGUAGES CXX)

set(ROJORHI_DIR "${CMAKE_CURRENT_LIST_DIR}/RojoRHI" CACHE PATH "The RojoRHI release tree")
set(ROJORHI_BACKEND null CACHE STRING "Backend for RojoRHI: null, d3d12, vulkan or metal4")

# RojoRHI's own CMake refuses a backend of another platform, so this check names only what CMake builds at all.
if(NOT ROJORHI_BACKEND MATCHES "^(null|d3d12|vulkan|metal4)$")
    message(FATAL_ERROR "ROJORHI_BACKEND is '${ROJORHI_BACKEND}', but the starter builds with CMake on null, d3d12, vulkan and metal4 only.")
endif()

# The CMake modules this file includes below came after 1.3.3, so an older RojoRHI is refused here, by name.
foreach(module Slang EmbedShader)
    if(NOT EXISTS "${ROJORHI_DIR}/CMake/${module}.cmake")
        message(FATAL_ERROR "There is no ${ROJORHI_DIR}/CMake/${module}.cmake: the starter needs a RojoRHI from the "
                            "same revision as itself, 1.4.0 or later.")
    endif()
endforeach()

# On d3d12, reuse the pieces `xmake setup -P .` fetched into RojoRHI/ThirdParty rather than fetching them again.
if(ROJORHI_BACKEND STREQUAL "d3d12" AND NOT ROJORHI_D3D12_THIRDPARTY_DIR
   AND EXISTS "${ROJORHI_DIR}/ThirdParty/agility")
    # A normal variable, not a cache entry: it shadows the empty cache entry that an earlier null configure of this build
    # directory left, and it never fixes a path in the cache.
    set(ROJORHI_D3D12_THIRDPARTY_DIR "${ROJORHI_DIR}/ThirdParty")
endif()
# On vulkan, likewise, use the headers setup fetched.
if(ROJORHI_BACKEND STREQUAL "vulkan" AND NOT ROJORHI_VULKAN_HEADERS_DIR
   AND EXISTS "${ROJORHI_DIR}/ThirdParty/vulkan-headers/include/vulkan/vulkan.h")
    set(ROJORHI_VULKAN_HEADERS_DIR "${ROJORHI_DIR}/ThirdParty/vulkan-headers")
endif()
# On metal4, likewise, use the metal-cpp checkout setup fetched, rather than fetching the same commit again.
if(ROJORHI_BACKEND STREQUAL "metal4" AND NOT ROJORHI_METAL_CPP_DIR
   AND EXISTS "${ROJORHI_DIR}/ThirdParty/metal-cpp/Metal/Metal.hpp")
    set(ROJORHI_METAL_CPP_DIR "${ROJORHI_DIR}/ThirdParty/metal-cpp")
endif()
add_subdirectory("${ROJORHI_DIR}" rojorhi EXCLUDE_FROM_ALL)

# The shader compiler, which RojoRHI's CMake/Slang.cmake resolves in this order: the -DSTARTER_SLANGC you name; else
# the one `xmake setup -P .` placed in RojoRHI/ThirdParty/slang; else, with STARTER_FETCH_SLANG on (the default), the
# Slang that RojoRHI/xmake/setup.lua pins, downloaded and checked into the build directory, with the DXC that a d3d12
# library needs beside it on Windows; else the configure fails. Nothing resolved is written to the cache, so a later
# configure resolves again.
set(STARTER_SLANGC "" CACHE FILEPATH "The Slang compiler that packages Shaders/Starter.slang; empty to resolve one")
option(STARTER_FETCH_SLANG "Fetch the pinned Slang when no compiler is named or set up" ON)
include("${ROJORHI_DIR}/CMake/Slang.cmake")
include("${ROJORHI_DIR}/CMake/EmbedShader.cmake")
rojorhi_slang_resolve(starter_slangc STARTER)

# The backend's shader library, and the header that holds it as rojoRHI::embedded::kStarterLibrary: the same bytes and
# the same header the xmake build's rojorhi.slang rule writes, so main.cpp has no build-specific code. Each backend has
# directories of its own, as has vulkan's sets binding (ROJORHI_VULKAN_BINDING, the default on Android), so switching
# either option in a build directory always reaches an output that no other configuration wrote, with any generator.
rojorhi_shader_target(starter_shader_target)
set(starter_header_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/${starter_shader_target}")
rojorhi_embed_shader(StarterShaders
    SLANGC "${starter_slangc}"
    SOURCE "${CMAKE_CURRENT_LIST_DIR}/Shaders/Starter.slang"
    HEADER "${starter_header_dir}/Shaders.h"
    LIBRARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders/${starter_shader_target}")

# The Android app of Android/ is a shared library that a NativeActivity loads, not a program. Its Gradle build turns
# this on; without it the NDK builds the same executable as every other platform.
option(STARTER_ANDROID_APP "Build the shared library of the Android app under Android/" OFF)
if(STARTER_ANDROID_APP)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
        message(FATAL_ERROR "STARTER_ANDROID_APP builds for Android only; this platform is ${CMAKE_SYSTEM_NAME}")
    endif()
    # The NDK's glue between a NativeActivity and a program's own thread, in C.
    enable_language(C)
    set(starter_glue_dir "${CMAKE_ANDROID_NDK}/sources/android/native_app_glue")
    add_library(Starter SHARED Source/main.cpp Android/AndroidMain.cpp "${starter_glue_dir}/android_native_app_glue.c")
    set_source_files_properties(Source/main.cpp PROPERTIES COMPILE_DEFINITIONS main=starterMain)
    target_include_directories(Starter PRIVATE "${starter_glue_dir}")
    target_link_libraries(Starter PRIVATE android log)
else()
    add_executable(Starter Source/main.cpp)
endif()
add_dependencies(Starter StarterShaders)
target_include_directories(Starter PRIVATE "${starter_header_dir}")
target_link_libraries(Starter PRIVATE RojoRHI::RojoRHI)
# main.cpp checks the shader's values on every backend but Null, which runs no shader.
if(ROJORHI_BACKEND STREQUAL "null")
    target_compile_definitions(Starter PRIVATE STARTER_NULL_BACKEND)
endif()
# On d3d12 the runtime the executable loads, the Agility SDK and WARP, is staged beside it on each build; on any other
# backend the call does nothing.
rojorhi_d3d12_copy_runtime(Starter)

# The library's Release objects are compiled for link-time optimization, so the executable's Release build links with it
# too, which also lets calls into the library inline here.
include(CheckIPOSupported)
check_ipo_supported(RESULT starter_ipo LANGUAGES CXX)
if(starter_ipo)
    set_property(TARGET Starter PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

enable_testing()
if(NOT STARTER_ANDROID_APP)
    add_test(NAME Starter COMMAND Starter)
endif()
