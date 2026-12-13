# The starter's CMake build, written as a project outside RojoRHI writes its own: RojoRHI sits in RojoRHI/, a
# submodule of this project, and is added with add_subdirectory.
cmake_minimum_required(VERSION 3.22.4)
project(Starter LANGUAGES CXX)

set(ROJORHI_DIR "${CMAKE_CURRENT_LIST_DIR}/RojoRHI" CACHE PATH "The RojoRHI release tree")
set(ROJORHI_BACKEND null CACHE STRING "Backend for RojoRHI: null, d3d12 or metal4")

# RojoRHI's own CMake refuses a backend of another platform, so this check names only what CMake builds at all.
if(NOT ROJORHI_BACKEND STREQUAL "null" AND NOT ROJORHI_BACKEND STREQUAL "d3d12" AND NOT ROJORHI_BACKEND STREQUAL "metal4")
    message(FATAL_ERROR "ROJORHI_BACKEND is '${ROJORHI_BACKEND}', but the starter builds with CMake on null, d3d12 and metal4 only.")
endif()

# On d3d12, reuse the pieces `xmake setup -P .` fetched into RojoRHI/ThirdParty rather than fetching them again.
if(ROJORHI_BACKEND STREQUAL "d3d12" AND NOT ROJORHI_D3D12_THIRDPARTY_DIR
   AND EXISTS "${ROJORHI_DIR}/ThirdParty/agility")
    # A normal variable, not a cache entry: it shadows the empty cache entry that an earlier null configure of this build
    # directory left, and it never fixes a path in the cache.
    set(ROJORHI_D3D12_THIRDPARTY_DIR "${ROJORHI_DIR}/ThirdParty")
endif()
# On metal4, likewise, use the metal-cpp checkout setup fetched, rather than fetching the same commit again.
if(ROJORHI_BACKEND STREQUAL "metal4" AND NOT ROJORHI_METAL_CPP_DIR
   AND EXISTS "${ROJORHI_DIR}/ThirdParty/metal-cpp/Metal/Metal.hpp")
    set(ROJORHI_METAL_CPP_DIR "${ROJORHI_DIR}/ThirdParty/metal-cpp")
endif()
add_subdirectory("${ROJORHI_DIR}" rojorhi EXCLUDE_FROM_ALL)

# The shader compiler, which cmake/Slang.cmake resolves in this order: the -DSTARTER_SLANGC you name; else the one
# `xmake setup -P .` placed in RojoRHI/ThirdParty/slang; else, with STARTER_FETCH_SLANG on (the default), the Slang that
# RojoRHI/xmake/setup.lua pins, downloaded and checked into the build directory, with the DXC that a d3d12 library
# needs beside it on Windows; else the configure fails. Nothing resolved is written to the cache, so a later configure
# resolves again.
set(STARTER_SLANGC "" CACHE FILEPATH "The Slang compiler that packages Shaders/Starter.slang; empty to resolve one")
option(STARTER_FETCH_SLANG "Fetch the pinned Slang when no compiler is named or set up" ON)
include("${CMAKE_CURRENT_LIST_DIR}/cmake/Slang.cmake")
starter_slang_resolve(starter_slangc)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

# The backend's shader library, and the header that holds it as rojoRHI::embedded::kStarterLibrary: the same bytes and
# the same header the xmake build's rojorhi.slang rule writes, so main.cpp has no build-specific code.
# package_shaders.py names a library <name>.<backend>lib, and embed_library.py takes the backend as its format, as the
# xmake rule does. On metal4 the packaging needs the Metal toolchain, which the backend needs to build anyway.
set(starter_library_extension ${ROJORHI_BACKEND}lib)
# Each backend has directories of its own, so switching ROJORHI_BACKEND in a build directory always reaches an output
# that no other backend wrote, with any generator.
set(starter_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders/${ROJORHI_BACKEND}")
set(starter_library "${starter_shader_dir}/Starter.${starter_library_extension}")
set(starter_header_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/${ROJORHI_BACKEND}")
set(starter_header "${starter_header_dir}/Shaders.h")
set(starter_stamp "${starter_header_dir}/Shaders.stamp")
# The command's output is a stamp, and the header a byproduct: embed_library.py leaves an unchanged header alone, so the
# header's own time could not say that the command has run, and a build with nothing to do would package it again.
add_custom_command(
    OUTPUT "${starter_stamp}"
    BYPRODUCTS "${starter_header}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${starter_shader_dir}" "${starter_header_dir}"
    COMMAND "${Python3_EXECUTABLE}" "${ROJORHI_DIR}/Tools/package_shaders.py"
            --slangc "${starter_slangc}" --module-dir "${ROJORHI_DIR}/Shaders/RojoRHI"
            --target ${ROJORHI_BACKEND} --out "${starter_shader_dir}" "${CMAKE_CURRENT_LIST_DIR}/Shaders/Starter.slang"
    COMMAND "${Python3_EXECUTABLE}" "${ROJORHI_DIR}/Tools/embed_library.py"
            --out "${starter_header}" --format ${ROJORHI_BACKEND} --library "Starter=${starter_library}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${starter_stamp}"
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/Shaders/Starter.slang" "${ROJORHI_DIR}/Shaders/RojoRHI/RojoRHI.slang"
            "${starter_slangc}" "${ROJORHI_DIR}/Tools/package_shaders.py" "${ROJORHI_DIR}/Tools/shader_library.py"
            "${ROJORHI_DIR}/Tools/metal_readonly_buffers.py" "${ROJORHI_DIR}/Tools/embed_library.py"
    COMMENT "Packaging Starter.slang for ${ROJORHI_BACKEND}"
    VERBATIM)
add_custom_target(StarterShaders DEPENDS "${starter_stamp}")

add_executable(Starter Source/main.cpp)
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
add_test(NAME Starter COMMAND Starter)
