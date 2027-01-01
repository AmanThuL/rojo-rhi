# rojorhi_metal_compiler_identity(<out_file_var> NAME <name> SDK <sdk> FLOOR <major.minor>
#                                 [COMPILER <metal> SDK_PATH <sdk path>])
# sets <out_file_var> to a file of the build folder that holds the identity of the Metal compiler as one line, which
# the commands that compile or link Metal code depend on, so that another compiler or SDK builds their outputs again, as
# xmake/metal_compiler.lua does for the xmake rules; read its header for what the line holds and what it leaves out. A
# kept build folder otherwise holds .air files and metallibs newer than their sources, which no build would compile
# again after an Xcode or Metal toolchain update.
#
# The two callers run different commands, so each has an identity of its own. Without COMPILER the identity is that of
# `xcrun -sdk <sdk> metal`, which is what Tools/package_shaders.py runs at build time, so a shader library packaged by
# rojorhi_embed_shader depends on the file of that identity. ROJORHI_XCRUN must therefore be the xcrun that
# package_shaders.py finds on the PATH during the build: another one names another compiler than the one that
# packages. With COMPILER (and SDK_PATH, which it takes along) it is that of the resolved path, run with SDKROOT set to
# SDK_PATH as the kernels of CMakeLists.txt run it, and the SDK's version is read for SDK_PATH. Only the compiler is
# not asked of xcrun then, because the build never asks xcrun for it again; the SDK's version is still asked of xcrun,
# the one that find_program resolves. The two identities name the same compiler and the same line when xcrun resolves
# <sdk> to the compiler and to the SDK path that the kernels use, which is not so when CMAKE_OSX_SYSROOT names another
# SDK than the one rojorhi_embed_shader packages for. They also part after a configure, when a build run in
# another Xcode changes what the packaging runs and not what the kernels run, which no file of the build folder can
# show until the next configure.
#
# The file is <name>.txt in the build folder, one for each set of outputs: the caller names it, by the output directory
# of its kernels or by its shader target, whose name it makes of safe characters and ends with a hash of the exact name,
# so that names that differ only in case keep separate files on a case-insensitive disk. It is written only when its
# line changes, so a configure that finds the same compiler rebuilds nothing, and every change, back to an earlier
# compiler included, moves its time forward, which a file named by the compiler's path would not: one that returns to
# an old file would find it older than the outputs of the toolchain in between. A toolchain that only moves leaves the
# file alone, but Ninja still runs the kernel commands again, because their command lines name the compiler's path. The
# probes run once for each SDK, floor and compiler in a configure, for every caller in any directory, and never reuse
# the value of an earlier configure: the line is read from the compiler each time, and only the file is kept. The SDK's
# SDKSettings.json, when it exists, and the compiler that xcrun resolves are configure dependencies of the directory
# of the call that probes, because an SDK can change while the metal binary does not; CMake watches those of every
# directory, so the call that finds a cached answer adds none.
include("${CMAKE_CURRENT_LIST_DIR}/Metal4KernelTarget.cmake")

# Sets <out_var> to the first line that <command> prints, which must succeed and print one; <display> names the command
# in the message of the failure.
function(rojorhi_metal_probe out_var display)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    set(line "")
    if(output MATCHES "[^\r\n]+")
        string(STRIP "${CMAKE_MATCH_0}" line)
    endif()
    if(NOT result EQUAL 0 OR line STREQUAL "")
        if(result EQUAL 0)
            set(failure "printed nothing")
        else()
            string(STRIP "${errors}" errors)
            if(errors STREQUAL "")
                set(failure "failed (${result})")
            else()
                set(failure "failed (${result}: ${errors})")
            endif()
        endif()
        message(FATAL_ERROR "`${display}` ${failure}, so the Metal toolchain cannot be identified; install it with "
                            "`xcodebuild -downloadComponent MetalToolchain`")
    endif()
    set(${out_var} "${line}" PARENT_SCOPE)
endfunction()

function(rojorhi_metal_compiler_identity out_file_var)
    cmake_parse_arguments(PARSE_ARGV 1 identity "" "NAME;SDK;FLOOR;COMPILER;SDK_PATH" "")
    if("${identity_NAME}" STREQUAL "" OR "${identity_SDK}" STREQUAL "" OR "${identity_FLOOR}" STREQUAL "")
        message(FATAL_ERROR "rojorhi_metal_compiler_identity needs NAME, SDK and FLOOR")
    endif()
    if(identity_COMPILER AND NOT identity_SDK_PATH)
        message(FATAL_ERROR "rojorhi_metal_compiler_identity takes COMPILER with SDK_PATH")
    endif()
    if(identity_SDK_PATH AND NOT identity_COMPILER)
        message(FATAL_ERROR "rojorhi_metal_compiler_identity takes SDK_PATH with COMPILER")
    endif()
    if(identity_COMPILER)
        set(kind pinned)
    else()
        set(kind xcrun)
    endif()
    rojorhi_metal_target("${identity_SDK}" "${identity_FLOOR}" sdk_name os_name os_byte min_flag dir_tag)
    set(file "${CMAKE_BINARY_DIR}/rojorhi/MetalCompiler/${identity_NAME}.txt")
    string(SHA256 key "${kind}|${identity_SDK}|${identity_FLOOR}|${identity_COMPILER}|${identity_SDK_PATH}")
    # The property lives as long as the configure, which is what makes the answer good for another directory's call
    # and for no later configure. It holds the line, and not the file, because two callers with one answer write a
    # file each.
    get_property(known GLOBAL PROPERTY ROJORHI_METAL_IDENTITY_${key} SET)
    if(known)
        get_property(line GLOBAL PROPERTY ROJORHI_METAL_IDENTITY_${key})
    else()
        # xcrun must not be looked for in the root path of a toolchain file that cross-compiles: it is the host's tool.
        find_program(ROJORHI_XCRUN xcrun NO_CMAKE_FIND_ROOT_PATH)
        if(NOT ROJORHI_XCRUN)
            message(FATAL_ERROR "xcrun was not found, so the Metal toolchain cannot be identified; install Xcode and "
                                "`xcodebuild -downloadComponent MetalToolchain`")
        endif()
        if(identity_COMPILER)
            set(sdk_path "${identity_SDK_PATH}")
            set(sdk_argument "${identity_SDK_PATH}")
            rojorhi_metal_probe(compiler_line "${identity_COMPILER} --version"
                "${CMAKE_COMMAND}" -E env "SDKROOT=${sdk_path}" "${identity_COMPILER}" --version)
        else()
            set(sdk_argument "${identity_SDK}")
            execute_process(COMMAND "${ROJORHI_XCRUN}" -sdk "${identity_SDK}" --show-sdk-path
                            RESULT_VARIABLE path_result OUTPUT_VARIABLE sdk_path OUTPUT_STRIP_TRAILING_WHITESPACE
                            ERROR_QUIET)
            execute_process(COMMAND "${ROJORHI_XCRUN}" -sdk "${identity_SDK}" -f metal
                            RESULT_VARIABLE compiler_result OUTPUT_VARIABLE compiler OUTPUT_STRIP_TRAILING_WHITESPACE
                            ERROR_QUIET)
            if(NOT path_result EQUAL 0 OR NOT compiler_result EQUAL 0 OR NOT IS_ABSOLUTE "${compiler}")
                set(sdk_path "")
                set(compiler "")
            endif()
            # A compiler that moves or updates, which the identity line also names, configures again. The path is
            # absolute and normalized, so that Ninja never sees one file under two spellings.
            if(compiler)
                get_filename_component(compiler "${compiler}" ABSOLUTE)
                set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${compiler}")
            endif()
            rojorhi_metal_probe(compiler_line "xcrun -sdk ${identity_SDK} metal --version"
                "${ROJORHI_XCRUN}" -sdk "${identity_SDK}" metal --version)
        endif()
        rojorhi_metal_probe(sdk_version "xcrun -sdk ${sdk_argument} --show-sdk-version"
            "${ROJORHI_XCRUN}" -sdk "${sdk_argument}" --show-sdk-version)
        if(sdk_path AND EXISTS "${sdk_path}/SDKSettings.json")
            get_filename_component(settings "${sdk_path}/SDKSettings.json" ABSOLUTE)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${settings}")
        endif()

        # Only the first line of `metal --version` and the SDK's version: the other lines name the host and the install
        # directory, which change with no change of compiler, and MACOSX_DEPLOYMENT_TARGET never reaches a command that
        # passes the minimum-version flag.
        set(line "${compiler_line}, SDK ${sdk_version}, minimum ${os_name} ${identity_FLOOR}")
        set_property(GLOBAL PROPERTY ROJORHI_METAL_IDENTITY_${key} "${line}")
    endif()

    set(existing "")
    if(EXISTS "${file}")
        file(READ "${file}" existing)
    endif()
    # Writing an identical file would move its time forward and build every output again.
    if(NOT existing STREQUAL "${line}\n")
        file(WRITE "${file}" "${line}\n")
    endif()
    set(${out_file_var} "${file}" PARENT_SCOPE)
endfunction()
