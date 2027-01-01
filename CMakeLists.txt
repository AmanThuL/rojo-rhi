# The CMake build of RojoRHI, for a consumer that adds the library to its own CMake project from a
# release tree, with add_subdirectory or FetchContent (docs/guides/cmake-consumer.md). It declares
# the library target, RojoRHI, with the alias RojoRHI::RojoRHI, and, when the consumer names its
# ImGui target, the adapter RojoRHIImGui (CMake/ImGuiAdapter.cmake). xmake stays the development
# build: the tests, the examples and the shader rules build only there.
#
# It mirrors the RojoRHI target of xmake/targets.lua: one backend per build, chosen by an option,
# C++23, the public include directory Include/ and the private one Source/, link-time
# optimization in Release, and the same warnings. The Null, Metal 4, D3D12 and Vulkan backends build here,
# Vulkan on Windows and, cross-built with the NDK, on Android, where only a sets build opens a device.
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
        LANGUAGES NONE)

# Apply the iOS floor after project() loads any toolchain file, without mutating a consumer's cache; an explicit
# CMAKE_OSX_DEPLOYMENT_TARGET wins.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0)
endif()
enable_language(CXX)

# A standalone configure defaults to Debug, as xmake does; a consumer's build type is left alone.
if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# The backend compiled into RojoRHI; one backend per build. The default follows the
# xmake option: metal4 on a macOS host (except when targeting iOS), null elsewhere.
if(CMAKE_HOST_APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(rojorhi_default_backend metal4)
else()
    set(rojorhi_default_backend null)
endif()
set(ROJORHI_BACKEND "${rojorhi_default_backend}" CACHE STRING
    "Backend for RojoRHI: null (the GPU-free test backend; default on iOS and off macOS hosts), metal4 (macOS and iOS; default on a macOS host except for iOS), d3d12 (Windows) or vulkan (Windows, or Android arm64-v8a or x86_64)")
set_property(CACHE ROJORHI_BACKEND PROPERTY STRINGS null metal4 d3d12 vulkan)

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
# The vulkan backend's debug features, compiled in as a define with the values and default of xmake's
# rojorhi_vulkan_debug.
set(ROJORHI_VULKAN_DEBUG mode CACHE STRING
    "Vulkan debug features of a vulkan build: mode (the validation layer in Debug, nothing in Release), off, layer or sync")
set_property(CACHE ROJORHI_VULKAN_DEBUG PROPERTY STRINGS mode off layer sync)
set(ROJORHI_VULKAN_HEADERS_DIR "" CACHE PATH
    "A Vulkan-Headers checkout for the vulkan backend; empty fetches the commit xmake/setup.lua pins")
# How a vulkan build binds, with the values and default of xmake's rojorhi_vulkan_binding: sets on Android, where a
# device opens only in a sets build, and heap elsewhere.
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(rojorhi_default_vulkan_binding sets)
else()
    set(rojorhi_default_vulkan_binding heap)
endif()
set(ROJORHI_VULKAN_BINDING "${rojorhi_default_vulkan_binding}" CACHE STRING
    "How a vulkan build binds: heap (descriptor heaps; the default except on Android) or sets (one descriptor set; the default on Android, and a test configuration, not a capability, elsewhere)")
set_property(CACHE ROJORHI_VULKAN_BINDING PROPERTY STRINGS heap sets)
# The ImGui adapter, and the Slang compiler that packages its shader (CMake/ImGuiAdapter.cmake).
set(ROJORHI_IMGUI_TARGET "" CACHE STRING
    "The consumer's Dear ImGui target, declared before RojoRHI is added; empty declares no RojoRHIImGui")
option(ROJORHI_IMGUI "Require RojoRHIImGui: fail the configure when ROJORHI_IMGUI_TARGET names no target" OFF)
set(ROJORHI_SLANGC "" CACHE FILEPATH "The Slang compiler that packages the ImGui adapter's shader; empty to resolve one")
option(ROJORHI_FETCH_SLANG "Fetch the pinned Slang for the ImGui adapter when no compiler is named or set up" ON)

if(ROJORHI_BACKEND STREQUAL "metal4")
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
        message(FATAL_ERROR "ROJORHI_BACKEND=metal4 builds on macOS and iOS only; this platform is "
                            "${CMAKE_SYSTEM_NAME}, so use null")
    endif()
    # The backend creates a device only on macOS 26 or iOS 26 or later. An older deployment target
    # is the consumer's to choose, so it warns rather than fails.
    if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS 26.0)
        message(WARNING "RojoRHI: CMAKE_OSX_DEPLOYMENT_TARGET is ${CMAKE_OSX_DEPLOYMENT_TARGET}, below "
                        "the metal4 backend's floor of 26.0; an older OS is not verified")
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
elseif(ROJORHI_BACKEND STREQUAL "vulkan")
    # Windows and Android arm64-v8a or x86_64. The platform is CMAKE_SYSTEM_NAME's to say: ANDROID is
    # a variable a consumer can define on any platform.
    if(WIN32)
        # As for d3d12: MSVC or clang-cl, which is unverified, and the x64 of the backend's floor.
        if(NOT MSVC)
            message(FATAL_ERROR "ROJORHI_BACKEND=vulkan builds with MSVC; this compiler is "
                                "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
        endif()
        if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8
           OR (CMAKE_CXX_COMPILER_ARCHITECTURE_ID
               AND NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"))
            message(FATAL_ERROR "ROJORHI_BACKEND=vulkan builds for x64 only; this compiler targets "
                                "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
        endif()
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Android"
           AND CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|x86_64)$")
        # Clang, the NDK's or another the consumer chooses, which is unverified.
        if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            message(FATAL_ERROR "ROJORHI_BACKEND=vulkan builds for Android with Clang, as the NDK "
                                "ships; this compiler is ${CMAKE_CXX_COMPILER_ID} "
                                "${CMAKE_CXX_COMPILER_VERSION}")
        endif()
        # The ABI is what was asked for; a compiler target named apart from it can still be 32-bit.
        if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
            message(FATAL_ERROR "ROJORHI_BACKEND=vulkan builds for 64-bit Android only; the ABI is "
                                "${CMAKE_ANDROID_ARCH_ABI}, but this compiler's pointers are "
                                "${CMAKE_SIZEOF_VOID_P} bytes")
        endif()
    else()
        string(STRIP "${CMAKE_SYSTEM_NAME} ${CMAKE_ANDROID_ARCH_ABI}" rojorhi_platform)
        message(FATAL_ERROR "ROJORHI_BACKEND=vulkan builds with CMake on Windows and on Android "
                            "arm64-v8a or x86_64; this platform is ${rojorhi_platform}, so use null")
    endif()
    if(NOT ROJORHI_VULKAN_DEBUG MATCHES "^(mode|off|layer|sync)$")
        message(FATAL_ERROR "ROJORHI_VULKAN_DEBUG=${ROJORHI_VULKAN_DEBUG} is not a debug setting; the values are "
                            "mode, off, layer and sync")
    endif()
    if(NOT ROJORHI_VULKAN_BINDING MATCHES "^(heap|sets)$")
        message(FATAL_ERROR "ROJORHI_VULKAN_BINDING=${ROJORHI_VULKAN_BINDING} is not a binding; the values are "
                            "heap and sets")
    endif()
elseif(NOT ROJORHI_BACKEND STREQUAL "null")
    message(FATAL_ERROR "ROJORHI_BACKEND=${ROJORHI_BACKEND} is not a backend; the values are "
                        "null, metal4, d3d12 and vulkan")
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
elseif(ROJORHI_BACKEND STREQUAL "vulkan")
    file(GLOB rojorhi_backend_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/Vulkan/*.cpp")
    # Two files are the sets binding's and do not compile without its define; a heap build leaves them out, as xmake.
    if(NOT ROJORHI_VULKAN_BINDING STREQUAL "sets")
        list(FILTER rojorhi_backend_sources EXCLUDE REGEX "/Source/Backends/Vulkan/Vulkan(Blocks|Sets)[.]cpp$")
    endif()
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
    include("${PROJECT_SOURCE_DIR}/CMake/Metal4KernelTarget.cmake")
    if(CMAKE_OSX_SYSROOT)
        set(rojorhi_metal_sdk "${CMAKE_OSX_SYSROOT}")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(rojorhi_metal_sdk iphoneos)
    else()
        set(rojorhi_metal_sdk macosx)
    endif()
    set(rojorhi_metal_floor "${ROJORHI_METAL_FLOOR}")
    rojorhi_metal_target("${rojorhi_metal_sdk}" "${rojorhi_metal_floor}"
        rojorhi_metal_sdk_name rojorhi_metal_os_name rojorhi_metal_os_byte
        rojorhi_metal_min_flag rojorhi_metal_dir_tag)
    # xcrun is the host's tool, so a toolchain file that cross-compiles and sets a root path cannot hide it.
    find_program(ROJORHI_XCRUN xcrun NO_CMAKE_FIND_ROOT_PATH)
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
    # Absolute and normalized, so that Ninja never sees one file under two spellings.
    get_filename_component(rojorhi_metal_dependency "${rojorhi_metal}" ABSOLUTE)
    get_filename_component(rojorhi_metallib_dependency "${rojorhi_metallib}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rojorhi_metal_dependency}"
                 "${rojorhi_metallib_dependency}")
    # Every kernel command depends on a file that holds the identity of this compiler and SDK, as xmake records it
    # beside its outputs: a kept build folder holds .air files and a metallib newer than their sources, which an
    # updated Xcode or Metal toolchain would otherwise leave in place. The file changes only with the identity, so a
    # configure that finds the same compiler builds nothing again.
    include("${PROJECT_SOURCE_DIR}/CMake/Metal4CompilerIdentity.cmake")
    rojorhi_metal_compiler_identity(rojorhi_metal_identity
        NAME "kernels-${rojorhi_metal_dir_tag}-${rojorhi_metal_floor}"
        SDK "${rojorhi_metal_sdk}" FLOOR "${rojorhi_metal_floor}"
        COMPILER "${rojorhi_metal}" SDK_PATH "${rojorhi_metal_sdk_path}")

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
    #
    # The kernels target the backend's floor, macOS 26, as xmake's do; without a minimum the
    # AIR targets the build host's macOS. CMAKE_OSX_DEPLOYMENT_TARGET does not reach them: a library for
    # macOS 26 loads on every later macOS, so a consumer's higher target needs nothing else, and a lower
    # one cannot lower the backend's floor. The header step fails on a library that targets another.
    file(GLOB rojorhi_kernels CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Source/Backends/Metal4/Kernels/*.metal")
    list(SORT rojorhi_kernels)
    if(NOT rojorhi_kernels)
        message(FATAL_ERROR "Source/Backends/Metal4/Kernels holds no .metal kernel files")
    endif()
    set(rojorhi_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/rojorhi")
    # The directory names the target OS and floor, so a kept build folder compiles again when either changes, even one
    # configured afresh, where no record of the old compile command is left.
    set(rojorhi_kernel_dir "${rojorhi_generated_dir}/Metal4Kernels/${rojorhi_metal_dir_tag}-${rojorhi_metal_floor}")
    set(rojorhi_kernel_airs "")
    foreach(kernel IN LISTS rojorhi_kernels)
        get_filename_component(name "${kernel}" NAME_WE)
        set(air "${rojorhi_kernel_dir}/${name}.air")
        add_custom_command(OUTPUT "${air}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${rojorhi_kernel_dir}"
            COMMAND "${CMAKE_COMMAND}" -E env "SDKROOT=${rojorhi_metal_sdk_path}"
                    "${rojorhi_metal}" -std=metal4.0 "${rojorhi_metal_min_flag}"
                    -c "${kernel}" -o "${air}"
            DEPENDS "${kernel}" "${rojorhi_metal_identity}"
            COMMENT "metal ${name}.metal"
            VERBATIM)
        list(APPEND rojorhi_kernel_airs "${air}")
    endforeach()
    set(rojorhi_kernel_library "${rojorhi_kernel_dir}/Metal4Kernels.metallib")
    add_custom_command(OUTPUT "${rojorhi_kernel_library}"
        COMMAND "${CMAKE_COMMAND}" -E env "SDKROOT=${rojorhi_metal_sdk_path}"
                "${rojorhi_metallib}" ${rojorhi_kernel_airs} -o "${rojorhi_kernel_library}"
        DEPENDS ${rojorhi_kernel_airs} "${rojorhi_metal_identity}"
        COMMENT "metallib Metal4Kernels.metallib"
        VERBATIM)
    # Keep the macOS header path intact; put iOS headers beside their destination-specific metallib so switching
    # device and simulator in one build tree with --fresh cannot reuse the other destination's header.
    if(rojorhi_metal_sdk_name STREQUAL "macosx")
        set(rojorhi_kernel_header_dir "${rojorhi_generated_dir}")
    else()
        set(rojorhi_kernel_header_dir "${rojorhi_kernel_dir}")
    endif()
    set(rojorhi_kernel_header "${rojorhi_kernel_header_dir}/Metal4KernelLibrary.h")
    set(rojorhi_kernel_script "${PROJECT_SOURCE_DIR}/CMake/Metal4KernelHeader.cmake")
    set(rojorhi_kernel_check "${PROJECT_SOURCE_DIR}/CMake/Metal4KernelTarget.cmake")
    # The header script leaves an unchanged header alone, so the header is touched: an output older than the command's
    # inputs would run the command on every build. A relink that changes no byte therefore recompiles what includes
    # the header once.
    add_custom_command(OUTPUT "${rojorhi_kernel_header}"
        COMMAND "${CMAKE_COMMAND}" "-DLIBRARY=${rojorhi_kernel_library}" "-DFLOOR=${rojorhi_metal_floor}"
                "-DSDK=${rojorhi_metal_sdk_name}" -P "${rojorhi_kernel_check}"
        COMMAND "${CMAKE_COMMAND}" "-DLIBRARY=${rojorhi_kernel_library}" "-DHEADER=${rojorhi_kernel_header}"
                -P "${rojorhi_kernel_script}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${rojorhi_kernel_header}"
        DEPENDS "${rojorhi_kernel_library}" "${rojorhi_kernel_check}" "${rojorhi_kernel_script}"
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

# The Vulkan backend's one input from outside its sources, the Vulkan headers. They come from ROJORHI_VULKAN_HEADERS_DIR
# when it names a checkout, and are otherwise the commit xmake/setup.lua pins, fetched at configure and checked, which is
# read from there so the two builds never compile against different headers. It compiles no shader and links no Vulkan
# library: the backend loads the system's loader, vulkan-1.dll on Windows and libvulkan.so on Android, at run time.
if(ROJORHI_BACKEND STREQUAL "vulkan")
    # A relative ROJORHI_VULKAN_HEADERS_DIR is resolved against the top-level source directory, the consumer's own
    # project, as ROJORHI_METAL_CPP_DIR is.
    if(ROJORHI_VULKAN_HEADERS_DIR)
        get_filename_component(rojorhi_vulkan_headers "${ROJORHI_VULKAN_HEADERS_DIR}" ABSOLUTE
                               BASE_DIR "${CMAKE_SOURCE_DIR}")
    else()
        include("${PROJECT_SOURCE_DIR}/CMake/VulkanHeaders.cmake")
        # A change to the pin alone configures again, which fetches the new commit into a directory of its own.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/xmake/setup.lua")
        rojorhi_vulkan_fetch("${CMAKE_BINARY_DIR}/_deps/rojorhi_vulkan_headers"
                             "${PROJECT_SOURCE_DIR}/xmake/setup.lua"
                             https://github.com/KhronosGroup/Vulkan-Headers.git rojorhi_vulkan_headers)
    endif()
    set(rojorhi_vulkan_header_files include/vulkan/vulkan.h)
    if(WIN32)
        list(APPEND rojorhi_vulkan_header_files include/vulkan/vulkan_win32.h)
    elseif(ANDROID)
        list(APPEND rojorhi_vulkan_header_files include/vulkan/vulkan_android.h)
    endif()
    foreach(file IN LISTS rojorhi_vulkan_header_files)
        if(NOT EXISTS "${rojorhi_vulkan_headers}/${file}")
            message(FATAL_ERROR "${rojorhi_vulkan_headers} holds no ${file}; ROJORHI_VULKAN_HEADERS_DIR names a "
                                "Vulkan-Headers checkout, or is left empty to fetch the pinned one")
        endif()
    endforeach()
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
# A target starts with the directories its parent project named with include_directories(), which the compiler would
# search before the headers this build selects, an older Vulkan or Agility SDK shadowing the pinned one. The library
# needs none of them, so it takes none, here and on RojoRHIMetalCpp.
set_property(TARGET RojoRHI PROPERTY INCLUDE_DIRECTORIES "")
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
    set_property(TARGET RojoRHIMetalCpp PROPERTY INCLUDE_DIRECTORIES "")
    target_include_directories(RojoRHIMetalCpp SYSTEM PRIVATE "${rojorhi_metal_cpp_dir}")
    rojorhi_target_settings(RojoRHIMetalCpp)
    set(rojorhi_metal_frameworks "-framework Metal" "-framework QuartzCore" "-framework Foundation")
    if(NOT rojorhi_metal_sdk_name STREQUAL "iphonesimulator")
        list(APPEND rojorhi_metal_frameworks "-framework MetalFX")
    endif()
    if(rojorhi_metal_sdk_name STREQUAL "iphonesimulator")
        set(rojorhi_metal_configured_sdk 2)
    elseif(rojorhi_metal_sdk_name STREQUAL "iphoneos")
        set(rojorhi_metal_configured_sdk 1)
    else()
        set(rojorhi_metal_configured_sdk 0)
    endif()
    target_compile_definitions(RojoRHIMetalCpp PRIVATE "ROJORHI_METAL_CONFIGURED_SDK=${rojorhi_metal_configured_sdk}")
    target_link_libraries(RojoRHIMetalCpp PUBLIC ${rojorhi_metal_frameworks})
    list(APPEND rojorhi_targets RojoRHIMetalCpp)

    target_include_directories(RojoRHI SYSTEM PRIVATE "${rojorhi_metal_cpp_dir}")
    target_include_directories(RojoRHI PRIVATE "${rojorhi_kernel_header_dir}")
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

# 64-bit Android devices may have 16 KB pages, where a program or shared library aligned to 4 KB does not load or crashes.
# An NDK before r28 aligns to 4 KB by default, so every link of RojoRHI asks for 16 KB, which also loads on 4 KB pages. A
# build that sets the NDK's ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES to OFF keeps the 4 KB it asks for.
if(CMAKE_SYSTEM_NAME STREQUAL "Android" AND CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|x86_64)$"
   AND (NOT DEFINED ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES OR ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES))
    target_link_options(RojoRHI INTERFACE "-Wl,-z,max-page-size=16384")
endif()

# The Vulkan backend's defines, the debug features and the sets binding above and on Windows the two that trim
# windows.h, are private, as xmake's are. The Vulkan headers are system headers, so their warnings stay theirs. On
# Windows user32 reaches every binary that links RojoRHI, and a Release build turns off C4702 and C4722 on the
# library, as xmake does: link-time code generation sees through the aborts of the entries this backend does not
# implement. On Android the Vulkan sources alone compile without -Wmissing-field-initializers, as in xmake: their
# aggregates set sType and value-initialize the rest.
if(ROJORHI_BACKEND STREQUAL "vulkan")
    string(TOUPPER "${ROJORHI_VULKAN_DEBUG}" rojorhi_vulkan_debug_define)
    if(WIN32)
        target_compile_definitions(RojoRHI PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    endif()
    target_compile_definitions(RojoRHI PRIVATE ROJORHI_VULKAN_DEBUG_${rojorhi_vulkan_debug_define})
    if(ROJORHI_VULKAN_BINDING STREQUAL "sets")
        target_compile_definitions(RojoRHI PRIVATE ROJORHI_VULKAN_SETS)
    endif()
    target_include_directories(RojoRHI SYSTEM PRIVATE "${rojorhi_vulkan_headers}/include")
    if(WIN32)
        target_compile_options(RojoRHI PRIVATE "$<$<CONFIG:Release>:/wd4702;/wd4722>")
        target_link_libraries(RojoRHI PUBLIC user32)
    else()
        set_source_files_properties(${rojorhi_backend_sources} PROPERTIES
            COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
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

include("${PROJECT_SOURCE_DIR}/CMake/ImGuiAdapter.cmake")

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
