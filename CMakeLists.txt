# The CMake build of RojoRHI, for a consumer that adds the library to its own CMake project from a
# release tree, with add_subdirectory or FetchContent (docs/guides/cmake-consumer.md). It declares
# the library target alone, RojoRHI, with the alias RojoRHI::RojoRHI. xmake stays the development
# build: the tests, the ImGui adapter, the examples and the shader rules build only there.
#
# It mirrors the RojoRHI target of xmake/targets.lua: one backend per build, chosen by an option,
# C++23, the public include directory Include/ and the private one Source/, link-time
# optimization in Release, and the same warnings. The Null, Metal 4 and D3D12 backends build here.
# From 3.22.4 on, every CMake release maps AppleClang to C++23; 3.22.0 to 3.22.3 do not, and 3.21
# does only from 3.21.7.
cmake_minimum_required(VERSION 3.22.4)

# The version is read from the public header, which owns it.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/Include/rojoRHI/RHI.h" rojorhi_version_lines
     REGEX "^#define ROJORHI_VERSION_(MAJOR|MINOR|PATCH) [0-9]+$")
foreach(part MAJOR MINOR PATCH)
    string(REGEX MATCH "ROJORHI_VERSION_${part} ([0-9]+)" rojorhi_match "${rojorhi_version_lines}")
    if(NOT rojorhi_match)
        message(FATAL_ERROR "Include/rojoRHI/RHI.h defines no ROJORHI_VERSION_${part}")
    endif()
    set(rojorhi_version_${part} "${CMAKE_MATCH_1}")
endforeach()

project(RojoRHI
        VERSION ${rojorhi_version_MAJOR}.${rojorhi_version_MINOR}.${rojorhi_version_PATCH}
        DESCRIPTION "An address-first rendering hardware interface in dependency-free C++23"
        LANGUAGES CXX)

# A standalone configure defaults to Debug, as xmake does; a consumer's build type is left alone.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# The backend compiled into RojoRHI; one backend per build. The default follows the
# xmake option: metal4 on a macOS host, null elsewhere.
if(CMAKE_HOST_APPLE)
    set(rojorhi_default_backend metal4)
else()
    set(rojorhi_default_backend null)
endif()
set(ROJORHI_BACKEND "${rojorhi_default_backend}" CACHE STRING
    "Backend for RojoRHI: null (the GPU-free test backend), metal4 (macOS) or d3d12 (Windows)")
set_property(CACHE ROJORHI_BACKEND PROPERTY STRINGS null metal4 d3d12)

option(ROJORHI_LTO "Compile RojoRHI with link-time optimization in Release builds" ON)
option(ROJORHI_WARNINGS_AS_ERRORS "Fail the build of RojoRHI's own sources on a warning" OFF)
set(ROJORHI_METAL_CPP_DIR "" CACHE PATH
    "A metal-cpp checkout for the metal4 backend; empty fetches the commit xmake/setup.lua pins")
# The d3d12 backend's adapter and debug features, compiled in as defines with the values and defaults of xmake's
# rojorhi_d3d12_adapter and rojorhi_d3d12_debug: the library reads no environment variable.
set(ROJORHI_D3D12_ADAPTER hardware CACHE STRING
    "Adapter a d3d12 build creates its device on: hardware or warp (the software rasterizer)")
set_property(CACHE ROJORHI_D3D12_ADAPTER PROPERTY STRINGS hardware warp)
set(ROJORHI_D3D12_DEBUG mode CACHE STRING
    "D3D12 debug features of a d3d12 build: mode (the debug layer in Debug, nothing in Release), off, layer or gbv")
set_property(CACHE ROJORHI_D3D12_DEBUG PROPERTY STRINGS mode off layer gbv)
set(ROJORHI_D3D12_THIRDPARTY_DIR "" CACHE PATH
    "The d3d12 backend's third-party directory, laid out as xmake setup lays out ThirdParty/; empty fetches the pins of xmake/setup.lua")

if(ROJORHI_BACKEND STREQUAL "metal4")
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        message(FATAL_ERROR "ROJORHI_BACKEND=metal4 builds on macOS only; this platform is "
                            "${CMAKE_SYSTEM_NAME}, so use null")
    endif()
    # The backend creates a device only on macOS 26 or later. An older deployment target
    # is the consumer's to choose, so it warns rather than fails.
    if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 26.0)
        message(WARNING "RojoRHI: CMAKE_OSX_DEPLOYMENT_TARGET is ${CMAKE_OSX_DEPLOYMENT_TARGET}, below "
                        "the metal4 backend's floor of macOS 26; an older macOS is not verified")
    endif()
elseif(ROJORHI_BACKEND STREQUAL "d3d12")
    if(NOT WIN32)
        message(FATAL_ERROR "ROJORHI_BACKEND=d3d12 builds on Windows only; this platform is "
                            "${CMAKE_SYSTEM_NAME}, so use null")
    endif()
    # The backend builds with a compiler CMake counts as MSVC: cl, and clang-cl, which is admitted but unverified.
    # Its runtime and DXC are the x64 builds.
    if(NOT MSVC)
        message(FATAL_ERROR "ROJORHI_BACKEND=d3d12 builds with MSVC; this compiler is "
                            "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
    endif()
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR (CMAKE_CXX_COMPILER_ARCHITECTURE_ID
                                           AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"))
        message(FATAL_ERROR "ROJORHI_BACKEND=d3d12 builds for x64 only; this compiler targets "
                            "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
    endif()
    # The Visual Studio generator marks SYSTEM include directories external (/external:I) only from CMake 3.24; an
    # earlier one passes the Agility SDK and FidelityFX headers as ordinary ones, so their warnings are RojoRHI's.
    # With warnings as errors that can fail the build on a third party's header, so the configure refuses it there,
    # and otherwise warns.
    if(CMAKE_GENERATOR MATCHES "^Visual Studio" AND CMAKE_VERSION VERSION_LESS 3.24)
        if(ROJORHI_WARNINGS_AS_ERRORS)
            message(FATAL_ERROR "ROJORHI_BACKEND=d3d12 with the Visual Studio generator and ROJORHI_WARNINGS_AS_ERRORS "
                                "needs CMake 3.24 or later, which marks the third-party headers external; this is "
                                "CMake ${CMAKE_VERSION}")
        endif()
        message(WARNING "RojoRHI: CMake ${CMAKE_VERSION}'s Visual Studio generator does not mark the Agility SDK and "
                        "FidelityFX headers external, so their warnings show in RojoRHI's build; CMake 3.24 or later "
                        "does")
    endif()
    if(NOT ROJORHI_D3D12_ADAPTER MATCHES "^(hardware|warp)$")
        message(FATAL_ERROR "ROJORHI_D3D12_ADAPTER=${ROJORHI_D3D12_ADAPTER} is not an adapter; the values are "
                            "hardware and warp")
    endif()
    if(NOT ROJORHI_D3D12_DEBUG MATCHES "^(mode|off|layer|gbv)$")
        message(FATAL_ERROR "ROJORHI_D3D12_DEBUG=${ROJORHI_D3D12_DEBUG} is not a debug setting; the values are "
                            "mode, off, layer and gbv")
    endif()
elseif(NOT ROJORHI_BACKEND STREQUAL "null")
    message(FATAL_ERROR "ROJORHI_BACKEND=${ROJORHI_BACKEND} is not a backend; the values are "
                        "null, metal4 and d3d12")
endif()

# The public header returns std::expected and the library formats its messages with std::format,
# the two C++23 and C++20 library features a compiler can lack with one standard library and have
# with another (GCC 12's libstdc++ has the first and not the second). Each is checked by compiling a
# use of it under C++23, the standard the target requires, with the flag CMake gives this compiler.
function(rojorhi_check_standard_library)
    include(CheckCXXSourceCompiles)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    check_cxx_source_compiles([[
#include <expected>
int main() { std::expected<int, int> value = 1; return *value - 1; }
]] ROJORHI_HAS_STD_EXPECTED)
    check_cxx_source_compiles([[
#include <format>
int main() { return std::format("{}", 1) == "1" ? 0 : 1; }
]] ROJORHI_HAS_STD_FORMAT)
    set(missing "")
    foreach(feature expected format)
        string(TOUPPER "${feature}" name)
        if(NOT ROJORHI_HAS_STD_${name})
            list(APPEND missing "std::${feature}")
        endif()
    endforeach()
    if(missing)
        list(JOIN missing " and " missing)
        message(FATAL_ERROR "RojoRHI needs std::expected and std::format: the compiler "
                            "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} with its standard "
                            "library lacks a usable ${missing} under C++23")
    endif()
endfunction()
rojorhi_check_standard_library()

# The shared implementation, then the backend's sources; each backend adds its own branch here.
file(GLOB_RECURSE rojorhi_sources CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/Source/Base/*.cpp"
    "${PROJECT_SOURCE_DIR}/Source/Core/*.cpp")
if(ROJORHI_BACKEND STREQUAL "null")
    file(GLOB rojorhi_backend_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/Null/*.cpp")
elseif(ROJORHI_BACKEND STREQUAL "metal4")
    file(GLOB rojorhi_backend_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/Metal4/*.cpp")
elseif(ROJORHI_BACKEND STREQUAL "d3d12")
    file(GLOB rojorhi_backend_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/D3D12/*.cpp")
endif()

# The Metal 4 backend's two inputs from outside its sources. metal-cpp, the C++ interface to Metal,
# is the consumer's checkout when ROJORHI_METAL_CPP_DIR names one, and otherwise the commit
# xmake/setup.lua pins, which is read from there so the two builds never pin different commits. Its
# kernels are compiled, as xmake/kernels.lua compiles them, into a header the backend includes.
if(ROJORHI_BACKEND STREQUAL "metal4")
    # The kernels compile with the Xcode and the SDK this configure finds: CMAKE_OSX_SYSROOT when the
    # consumer sets it, else macosx, and the Xcode that DEVELOPER_DIR or xcode-select names now. xcrun
    # resolves metal and metallib here, once, and the build runs those paths with SDKROOT set to
    # this SDK, as xcrun would, so a shell that selects another Xcode later builds with this one.
    # Each tool is a configure dependency: a toolchain that moves or updates configures again. Without
    # a Metal toolchain the backend has no kernels, so the configure stops here rather than at the
    # first kernel; Xcode 26 installs the toolchain as a separate component.
    if(CMAKE_OSX_SYSROOT)
        set(rojorhi_metal_sdk "${CMAKE_OSX_SYSROOT}")
    else()
        set(rojorhi_metal_sdk macosx)
    endif()
    find_program(ROJORHI_XCRUN xcrun)
    set(rojorhi_metal_tools_found FALSE)
    if(ROJORHI_XCRUN)
        execute_process(COMMAND "${ROJORHI_XCRUN}" -sdk "${rojorhi_metal_sdk}" --show-sdk-path
                        RESULT_VARIABLE rojorhi_sdk_result OUTPUT_VARIABLE rojorhi_metal_sdk_path
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        execute_process(COMMAND "${ROJORHI_XCRUN}" -sdk "${rojorhi_metal_sdk}" -f metal
                        RESULT_VARIABLE rojorhi_metal_result OUTPUT_VARIABLE rojorhi_metal
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        execute_process(COMMAND "${ROJORHI_XCRUN}" -sdk "${rojorhi_metal_sdk}" -f metallib
                        RESULT_VARIABLE rojorhi_metallib_result OUTPUT_VARIABLE rojorhi_metallib
                        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(rojorhi_sdk_result EQUAL 0 AND rojorhi_metal_result EQUAL 0 AND rojorhi_metallib_result EQUAL 0
           AND IS_ABSOLUTE "${rojorhi_metal}" AND IS_ABSOLUTE "${rojorhi_metallib}")
            execute_process(COMMAND "${CMAKE_COMMAND}" -E env "SDKROOT=${rojorhi_metal_sdk_path}"
                                    "${rojorhi_metal}" --version
                            RESULT_VARIABLE rojorhi_metal_version_result OUTPUT_QUIET ERROR_QUIET)
            if(rojorhi_metal_version_result EQUAL 0)
                set(rojorhi_metal_tools_found TRUE)
            endif()
        endif()
    endif()
    if(NOT rojorhi_metal_tools_found)
        message(FATAL_ERROR "`xcrun -sdk ${rojorhi_metal_sdk} metal --version` found no Metal toolchain, "
                            "which the metal4 backend needs to compile its kernels; install it with "
                            "`xcodebuild -downloadComponent MetalToolchain`")
    endif()
    message(STATUS "RojoRHI: Metal kernels compile with ${rojorhi_metal} against ${rojorhi_metal_sdk_path}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rojorhi_metal}" "${rojorhi_metallib}")

    # A relative ROJORHI_METAL_CPP_DIR is resolved against the top-level source directory, the
    # consumer's own project, whether RojoRHI is added with add_subdirectory or FetchContent.
    if(ROJORHI_METAL_CPP_DIR)
        get_filename_component(rojorhi_metal_cpp_dir "${ROJORHI_METAL_CPP_DIR}" ABSOLUTE
                               BASE_DIR "${CMAKE_SOURCE_DIR}")
    else()
        # A change to the pin alone configures again, which fetches the new commit.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/xmake/setup.lua")
        file(STRINGS "${PROJECT_SOURCE_DIR}/xmake/setup.lua" rojorhi_metal_cpp_pin
             REGEX "^local metalcpp_commit = \"[0-9a-f]+\"$")
        if(NOT rojorhi_metal_cpp_pin MATCHES "^local metalcpp_commit = \"([0-9a-f]+)\"$")
            message(FATAL_ERROR "xmake/setup.lua pins no single metal-cpp commit as `local metalcpp_commit`")
        endif()
        include(FetchContent)
        FetchContent_Declare(rojorhi_metal_cpp
            GIT_REPOSITORY https://github.com/apple/metal-cpp.git
            GIT_TAG "${CMAKE_MATCH_1}")
        FetchContent_MakeAvailable(rojorhi_metal_cpp)
        set(rojorhi_metal_cpp_dir "${rojorhi_metal_cpp_SOURCE_DIR}")
    endif()
    if(NOT EXISTS "${rojorhi_metal_cpp_dir}/Metal/Metal.hpp")
        message(FATAL_ERROR "${rojorhi_metal_cpp_dir} holds no Metal/Metal.hpp; ROJORHI_METAL_CPP_DIR "
                            "names a metal-cpp checkout, or is left empty to fetch the pinned one")
    endif()

    # Each kernel to AIR, the AIR files linked into one metallib, and its bytes written to
    # rojorhi/Metal4KernelLibrary.h as rojoRHI::metal4::kKernelLibrary. The flags are xmake's and
    # do not depend on the build type, so every configuration shares these outputs.
    file(GLOB rojorhi_kernels CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/Metal4/Kernels/*.metal")
    list(SORT rojorhi_kernels)
    if(NOT rojorhi_kernels)
        message(FATAL_ERROR "Source/Backends/Metal4/Kernels holds no .metal kernel files")
    endif()
    set(rojorhi_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/rojorhi")
    set(rojorhi_kernel_dir "${rojorhi_generated_dir}/Metal4Kernels")
    set(rojorhi_kernel_airs "")
    foreach(kernel IN LISTS rojorhi_kernels)
        get_filename_component(name "${kernel}" NAME_WE)
        set(air "${rojorhi_kernel_dir}/${name}.air")
        add_custom_command(OUTPUT "${air}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${rojorhi_kernel_dir}"
            COMMAND "${CMAKE_COMMAND}" -E env "SDKROOT=${rojorhi_metal_sdk_path}"
                    "${rojorhi_metal}" -std=metal4.0 -c "${kernel}" -o "${air}"
            DEPENDS "${kernel}"
            COMMENT "metal ${name}.metal"
            VERBATIM)
        list(APPEND rojorhi_kernel_airs "${air}")
    endforeach()
    set(rojorhi_kernel_library "${rojorhi_kernel_dir}/Metal4Kernels.metallib")
    add_custom_command(OUTPUT "${rojorhi_kernel_library}"
        COMMAND "${CMAKE_COMMAND}" -E env "SDKROOT=${rojorhi_metal_sdk_path}"
                "${rojorhi_metallib}" ${rojorhi_kernel_airs} -o "${rojorhi_kernel_library}"
        DEPENDS ${rojorhi_kernel_airs}
        COMMENT "metallib Metal4Kernels.metallib"
        VERBATIM)
    set(rojorhi_kernel_header "${rojorhi_generated_dir}/Metal4KernelLibrary.h")
    set(rojorhi_kernel_script "${PROJECT_SOURCE_DIR}/CMake/Metal4KernelHeader.cmake")
    add_custom_command(OUTPUT "${rojorhi_kernel_header}"
        COMMAND "${CMAKE_COMMAND}" "-DLIBRARY=${rojorhi_kernel_library}" "-DHEADER=${rojorhi_kernel_header}"
                -P "${rojorhi_kernel_script}"
        DEPENDS "${rojorhi_kernel_library}" "${rojorhi_kernel_script}"
        COMMENT "Embedding Metal4Kernels.metallib in Metal4KernelLibrary.h"
        VERBATIM)
    list(APPEND rojorhi_backend_sources "${rojorhi_kernel_header}")
endif()

# The D3D12 backend's inputs from outside its sources: the Agility SDK headers, the FidelityFX API headers and the DXC
# that compiles its kernels, and the runtime an executable loads, the Agility SDK, WARP and FidelityFX's DLLs
# (rojorhi_d3d12_copy_runtime, below). They come from ROJORHI_D3D12_THIRDPARTY_DIR when it names a directory laid out
# as `xmake setup` lays out ThirdParty/, and are otherwise fetched at configure, each checked by the SHA-256
# xmake/setup.lua pins, which is read from there so the two builds never use different files.
if(ROJORHI_BACKEND STREQUAL "d3d12")
    include("${PROJECT_SOURCE_DIR}/CMake/D3D12ThirdParty.cmake")
    # A relative ROJORHI_D3D12_THIRDPARTY_DIR is resolved against the top-level source directory, the consumer's own
    # project, as ROJORHI_METAL_CPP_DIR is.
    if(ROJORHI_D3D12_THIRDPARTY_DIR)
        get_filename_component(rojorhi_d3d12_thirdparty "${ROJORHI_D3D12_THIRDPARTY_DIR}" ABSOLUTE
                               BASE_DIR "${CMAKE_SOURCE_DIR}")
    else()
        # A change to a pin alone configures again, which fetches the new files into a directory of their own, so the
        # include and tool paths change and the build recompiles against them.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/xmake/setup.lua")
        rojorhi_d3d12_fetch("${CMAKE_BINARY_DIR}/_deps/rojorhi_d3d12_thirdparty" "${PROJECT_SOURCE_DIR}/xmake/setup.lua"
                            rojorhi_d3d12_thirdparty)
    endif()
    foreach(file agility/include/d3d12.h agility/bin/D3D12Core.dll agility/bin/d3d12SDKLayers.dll
                 warp/bin/d3d10warp.dll dxc/bin/x64/dxc.exe dxc/bin/x64/dxcompiler.dll dxc/bin/x64/dxil.dll
                 fidelityfx/include/api/include/ffx_api.h fidelityfx/include/upscalers/include/ffx_upscale.h)
        if(NOT EXISTS "${rojorhi_d3d12_thirdparty}/${file}")
            message(FATAL_ERROR "${rojorhi_d3d12_thirdparty} holds no ${file}; ROJORHI_D3D12_THIRDPARTY_DIR names a "
                                "directory laid out as `xmake setup` lays out ThirdParty/, or is left empty to fetch "
                                "the pins of xmake/setup.lua")
        endif()
    endforeach()

    # The DXC is resolved and run once here, so a missing or broken one stops the configure rather than the first
    # kernel. The pinned DXC validates and signs with its internal validator; dxil.dll is required only because
    # `xmake setup` keeps it there, so the two layouts stay one.
    set(rojorhi_dxc "${rojorhi_d3d12_thirdparty}/dxc/bin/x64/dxc.exe")
    execute_process(COMMAND "${rojorhi_dxc}" --version RESULT_VARIABLE rojorhi_dxc_result
                    OUTPUT_VARIABLE rojorhi_dxc_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT rojorhi_dxc_result EQUAL 0)
        message(FATAL_ERROR "`${rojorhi_dxc} --version` failed (${rojorhi_dxc_result}); the d3d12 backend needs "
                            "the DXC xmake/setup.lua pins to compile its kernels")
    endif()
    string(REGEX REPLACE "[\r\n]+" "; " rojorhi_dxc_version "${rojorhi_dxc_version}")
    message(STATUS "RojoRHI: D3D12 kernels compile with ${rojorhi_dxc} (${rojorhi_dxc_version})")

    # Each kernel compiled with xmake's flags to <name>.dxil, a cs_6_6 kernel with entry main, HLSL 2021 and warnings
    # as errors, and the bytes of each written to rojorhi/D3D12KernelLibrary.h as rojoRHI::d3d12::k<name>Kernel. The
    # flags do not depend on the build type, so every configuration shares these outputs, and a DXC whose executable or
    # compiler library changes compiles every kernel again.
    file(GLOB rojorhi_kernels CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/D3D12/Kernels/*.hlsl")
    list(SORT rojorhi_kernels)
    if(NOT rojorhi_kernels)
        message(FATAL_ERROR "Source/Backends/D3D12/Kernels holds no .hlsl kernel files")
    endif()
    set(rojorhi_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/rojorhi")
    set(rojorhi_kernel_dir "${rojorhi_generated_dir}/D3D12Kernels")
    set(rojorhi_kernel_names "")
    set(rojorhi_kernel_dxils "")
    foreach(kernel IN LISTS rojorhi_kernels)
        get_filename_component(name "${kernel}" NAME_WE)
        if(NOT name MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR "${kernel} does not name a C++ identifier, which its kernel's array is named after")
        endif()
        set(dxil "${rojorhi_kernel_dir}/${name}.dxil")
        add_custom_command(OUTPUT "${dxil}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${rojorhi_kernel_dir}"
            COMMAND "${rojorhi_dxc}" -T cs_6_6 -E main -HV 2021 -WX -Fo "${dxil}" "${kernel}"
            DEPENDS "${kernel}" "${rojorhi_dxc}" "${rojorhi_d3d12_thirdparty}/dxc/bin/x64/dxcompiler.dll"
            COMMENT "dxc ${name}.hlsl"
            VERBATIM)
        list(APPEND rojorhi_kernel_names "${name}")
        list(APPEND rojorhi_kernel_dxils "${dxil}")
    endforeach()
    list(JOIN rojorhi_kernel_names "," rojorhi_kernel_names)
    set(rojorhi_kernel_header "${rojorhi_generated_dir}/D3D12KernelLibrary.h")
    set(rojorhi_kernel_script "${PROJECT_SOURCE_DIR}/CMake/D3D12KernelHeader.cmake")
    add_custom_command(OUTPUT "${rojorhi_kernel_header}"
        COMMAND "${CMAKE_COMMAND}" "-DDXIL_DIR=${rojorhi_kernel_dir}" "-DNAMES=${rojorhi_kernel_names}"
                "-DHEADER=${rojorhi_kernel_header}" -P "${rojorhi_kernel_script}"
        DEPENDS ${rojorhi_kernel_dxils} "${rojorhi_kernel_script}"
        COMMENT "Embedding the D3D12 kernels in D3D12KernelLibrary.h"
        VERBATIM)
    list(APPEND rojorhi_backend_sources "${rojorhi_kernel_header}")
endif()

# The settings every target of the library takes: C++23 without extensions, position-independent
# code, and xmake's allextra with clang's unreachable-code warnings, which find what MSVC's C4702
# does. The warnings are private: they apply to RojoRHI's sources, never to a consumer's.
include(CheckCXXCompilerFlag)
function(rojorhi_target_settings target)
    target_compile_features(${target} PUBLIC cxx_std_23)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    # Position-independent, so a consumer's shared library or plugin can link the archive; a
    # consumer that sets CMAKE_POSITION_INDEPENDENT_CODE has the target initialized from it instead.
    if(NOT DEFINED CMAKE_POSITION_INDEPENDENT_CODE)
        set_target_properties(${target} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${ROJORHI_WARNINGS_AS_ERRORS}>:/WX>)
        return()
    endif()
    target_compile_options(${target} PRIVATE -Wall -Wextra $<$<BOOL:${ROJORHI_WARNINGS_AS_ERRORS}>:-Werror>)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(${target} PRIVATE -Wunreachable-code -Wunreachable-code-return)
    endif()
    # API reference, chapter 01: "Descriptor structs are plain aggregates whose fields carry
    # defaults, so designated initializers name only what differs." -Wextra warns on each such
    # initializer: GCC through -Wmissing-field-initializers, Clang 19 and later through
    # -Wmissing-designated-field-initializers, so each is turned off where the compiler has it.
    # The flag's own form is what is checked, since GCC accepts any -Wno- form it does not know.
    # Clang's older -Wmissing-field-initializers, for initializers that are not designated, stays on.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        check_cxx_compiler_flag(-Wmissing-field-initializers rojorhi_has_wmissing_field_initializers)
        if(rojorhi_has_wmissing_field_initializers)
            target_compile_options(${target} PRIVATE -Wno-missing-field-initializers)
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        check_cxx_compiler_flag(-Wmissing-designated-field-initializers
                                rojorhi_has_wmissing_designated_field_initializers)
        if(rojorhi_has_wmissing_designated_field_initializers)
            target_compile_options(${target} PRIVATE -Wno-missing-designated-field-initializers)
        endif()
    endif()
endfunction()

add_library(RojoRHI STATIC ${rojorhi_sources} ${rojorhi_backend_sources})
add_library(RojoRHI::RojoRHI ALIAS RojoRHI)
target_include_directories(RojoRHI
    PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/Include>"
    PRIVATE "${PROJECT_SOURCE_DIR}/Source")
rojorhi_target_settings(RojoRHI)
set(rojorhi_targets RojoRHI)

# The one metal-cpp implementation unit, RojoRHIMetalCpp: it emits the Objective-C class and
# selector tables every metal-cpp caller links against, so a binary links exactly one copy, and a
# consumer that calls metal-cpp itself defines no table of its own. The frameworks reach every
# binary that links RojoRHI. metal-cpp's headers are system headers, so their warnings stay theirs.
if(ROJORHI_BACKEND STREQUAL "metal4")
    add_library(RojoRHIMetalCpp STATIC "${PROJECT_SOURCE_DIR}/Source/Backends/Metal4/MetalCpp/MetalCppImpl.cpp")
    target_include_directories(RojoRHIMetalCpp SYSTEM PRIVATE "${rojorhi_metal_cpp_dir}")
    rojorhi_target_settings(RojoRHIMetalCpp)
    target_link_libraries(RojoRHIMetalCpp
        PUBLIC "-framework Metal" "-framework MetalFX" "-framework QuartzCore" "-framework Foundation")
    list(APPEND rojorhi_targets RojoRHIMetalCpp)

    target_include_directories(RojoRHI SYSTEM PRIVATE "${rojorhi_metal_cpp_dir}")
    target_include_directories(RojoRHI PRIVATE "${rojorhi_generated_dir}")
    target_link_libraries(RojoRHI PUBLIC RojoRHIMetalCpp "-framework CoreGraphics")
endif()

# The D3D12 backend's defines, the adapter and debug features above and the two that trim windows.h, are private, as
# xmake's are. The Agility SDK and FidelityFX headers are system headers, so their warnings stay theirs, and they come
# before the Windows SDK's older d3d12.h. The system libraries reach every binary that links RojoRHI: user32 for
# IsWindow, the surface check, and shell32 and ole32 for the folder the PIX capturer is found under.
if(ROJORHI_BACKEND STREQUAL "d3d12")
    string(TOUPPER "${ROJORHI_D3D12_ADAPTER}" rojorhi_d3d12_adapter_define)
    string(TOUPPER "${ROJORHI_D3D12_DEBUG}" rojorhi_d3d12_debug_define)
    target_compile_definitions(RojoRHI PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX
        ROJORHI_D3D12_ADAPTER_${rojorhi_d3d12_adapter_define} ROJORHI_D3D12_DEBUG_${rojorhi_d3d12_debug_define})
    target_include_directories(RojoRHI SYSTEM PRIVATE "${rojorhi_d3d12_thirdparty}/agility/include"
                                                      "${rojorhi_d3d12_thirdparty}/fidelityfx/include")
    target_include_directories(RojoRHI PRIVATE "${rojorhi_generated_dir}")
    target_link_libraries(RojoRHI PUBLIC d3d12 dxgi dxguid user32 shell32 ole32)
    set_property(GLOBAL PROPERTY ROJORHI_D3D12_THIRDPARTY "${rojorhi_d3d12_thirdparty}")
    set_property(GLOBAL PROPERTY ROJORHI_D3D12_RUNTIME_SCRIPT "${PROJECT_SOURCE_DIR}/CMake/D3D12Runtime.cmake")
endif()

# rojorhi_d3d12_copy_runtime(<target>) stages the D3D12 runtime an executable loads from its own directory there, as
# xmake's rojorhi.d3d12_runtime rule does, for running the executable from its build directory: the Agility SDK's
# D3D12Core.dll and d3d12SDKLayers.dll into D3D12/, WARP's d3d10warp.dll beside the executable, and FidelityFX's loader
# and upscaler DLLs beside it when the third-party directory holds them (the backend lists FSR only when its loader
# loads, so their absence is a supported state). It is the development and test layout, not what a release ships:
# WARP's licence is for development and testing alone, and the guide names the files a release ships. The backend opens
# the runtime in D3D12/ beside the executable through the Agility SDK's device factory, so the executable exports no
# D3D12SDKVersion or D3D12SDKPath.
#
# The staging is a target of its own, <target>_rojorhi_d3d12_runtime, which <target> depends on and which runs on every
# build, so a staged file that is missing or differs from its source is copied again without a relink;
# CMake/D3D12Runtime.cmake copies only what differs, and removes a FidelityFX DLL whose source has gone. On any other
# backend the function does nothing, so a consumer that builds for several calls it unconditionally.
function(rojorhi_d3d12_copy_runtime target)
    get_property(thirdparty GLOBAL PROPERTY ROJORHI_D3D12_THIRDPARTY)
    get_property(script GLOBAL PROPERTY ROJORHI_D3D12_RUNTIME_SCRIPT)
    if(NOT thirdparty)
        return()
    endif()
    get_target_property(type ${target} TYPE)
    if(NOT type STREQUAL "EXECUTABLE")
        message(FATAL_ERROR "rojorhi_d3d12_copy_runtime(${target}): ${target} is a ${type}, and the runtime is "
                            "loaded from beside the process's executable, so it is staged for an executable only")
    endif()
    add_custom_target(${target}_rojorhi_d3d12_runtime
        COMMAND "${CMAKE_COMMAND}" "-DTHIRDPARTY=${thirdparty}" "-DDESTINATION=$<TARGET_FILE_DIR:${target}>"
                -P "${script}"
        COMMENT "Staging the D3D12 runtime beside ${target}"
        VERBATIM)
    add_dependencies(${target} ${target}_rojorhi_d3d12_runtime)
endfunction()

# Release builds use link-time optimization, so a call into the library inlines into its caller.
# A consumer's Release targets set the same property for the call to inline into their
# code; ROJORHI_LTO=OFF is for a consumer whose linker cannot read link-time-optimized objects.
if(ROJORHI_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT rojorhi_ipo OUTPUT rojorhi_ipo_output LANGUAGES CXX)
    if(NOT rojorhi_ipo)
        message(WARNING "RojoRHI: link-time optimization is unavailable, so Release builds "
                        "without it: ${rojorhi_ipo_output}")
    endif()
else()
    set(rojorhi_ipo OFF)
endif()
if(rojorhi_ipo)
    set_property(TARGET ${rojorhi_targets} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    # Clang's link-time-optimized objects are LLVM bitcode, which the link reads only when it passes
    # the same flag, so the flag reaches every Release link of RojoRHI: a consumer target without
    # the property still links, without the inlining. Only where the compiler driver links, as with
    # the GNU-style driver; clang-cl's link runs lld-link, which rejects the flag.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
        target_link_options(RojoRHI INTERFACE "$<$<CONFIG:Release>:${CMAKE_CXX_COMPILE_OPTIONS_IPO}>")
    endif()
else()
    # A target is created with the parent's CMAKE_INTERPROCEDURAL_OPTIMIZATION and its per-build-type
    # forms, so without link-time optimization every one of them is cleared on RojoRHI.
    set(rojorhi_configs Debug Release RelWithDebInfo MinSizeRel ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
    list(REMOVE_DUPLICATES rojorhi_configs)
    set_property(TARGET ${rojorhi_targets} PROPERTY INTERPROCEDURAL_OPTIMIZATION OFF)
    foreach(config IN LISTS rojorhi_configs)
        string(TOUPPER "${config}" config)
        set_property(TARGET ${rojorhi_targets} PROPERTY INTERPROCEDURAL_OPTIMIZATION_${config} OFF)
    endforeach()
endif()
