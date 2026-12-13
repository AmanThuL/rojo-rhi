# The Slang compiler for a CMake build that has no `xmake setup -P .` behind it: this module fetches the compiler
# `xmake setup` fetches, into the build directory, so a project that packages its own shaders needs nothing but CMake.
# Copy it, with its callers' lines in CMakeLists.txt, into a project of your own.
#
# The pin, the archive hashes and the compiler's own hash are read from RojoRHI's xmake/setup.lua, so the two builds
# never fetch different files and a RojoRHI release that moves the pin moves this fetch with it; nothing is copied
# here. The archive of the host is downloaded, its SHA-256 is checked before anything is extracted from it, and the
# compiler binary's own hash is checked after extraction, as setup checks them. On Linux every file setup checks is
# checked; on Windows the pinned DXC is fetched the same way, and `dxc.exe`, `dxcompiler.dll` and `dxil.dll` are
# placed beside `slangc.exe`, where Slang loads them from to produce DXIL for d3d12.
#
# The tree lands in <build>/_deps/starter_slang-<id>, where <id> is the start of the SHA-256 of every value read from
# setup.lua: a changed pin is a new directory, and the directories of earlier pins are removed. A marker written last
# says the tree is whole, so an interrupted fetch is fetched again, and the compiler's hash is checked on every
# configure, so a tampered or partial tree is fetched again too. The marker holds the hash of each archive, one to a
# line, and on Windows then one `<file>=<sha256>` line for each of the three DXC files placed beside the compiler, each
# hash taken from the file as it was placed. On Linux and macOS the compiler must also still be executable.
#
# A host with no pin in setup.lua, which is any but Windows x64, Linux x86-64 and macOS arm64, fails the configure; name
# the compiler with -DSTARTER_SLANGC=<path> there. With the script-mode form below the module prints the values it
# reads, which the Tools tests compare with setup.lua:
#
#   cmake -DSTARTER_SLANG_PRINT_PINS=<setup.lua> -P Slang.cmake
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cmake_minimum_required(VERSION 3.22.4)
endif()

# The names of the values read as `local <name> = "<value>"`, each a version or file name, or, when it ends in _sha256, a
# SHA-256.
set(starter_slang_value_names slang_pin slang_sha256 slang_macos_archive_sha256 slang_windows_sha256
    slang_windows_archive_sha256 slang_linux_archive_sha256 dxc_pin dxc_archive dxc_sha256)

# Reads the values of `starter_slang_value_names` of `setup` into <prefix>_<name>, and the Linux file table into
# <prefix>_slang_linux_files, a list of `<path>|<sha256>` entries. Each value is a `local <name> = "<value>"` line,
# and each file a `{path = "...", sha256 = "..."}` entry whose fields may break across lines; any other form fails, so a
# reformatted setup.lua stops the configure rather than fetching the wrong files.
function(starter_slang_read_pins setup prefix)
    file(READ "${setup}" text)
    set(text "\n${text}")
    foreach(name IN LISTS starter_slang_value_names)
        string(REGEX MATCHALL "\nlocal ${name} *= *\"[^\"\r\n]*\"" matches "${text}")
        list(LENGTH matches count)
        if(NOT count EQUAL 1)
            message(FATAL_ERROR "${setup} pins no single Slang value as `local ${name} = \"...\"`")
        endif()
        string(REGEX MATCH "\"([^\"]*)\"" quoted "${matches}")
        set(value "${CMAKE_MATCH_1}")
        if(name MATCHES "_sha256$")
            string(LENGTH "${value}" length)
            if(NOT value MATCHES "^[0-9a-f]+$" OR NOT length EQUAL 64)
                message(FATAL_ERROR "${setup}: ${name} is not a SHA-256: ${value}")
            endif()
        elseif(NOT value MATCHES "^[A-Za-z0-9][A-Za-z0-9._-]*$")
            # These become a URL and a file name, so nothing else is let through.
            message(FATAL_ERROR "${setup}: ${name} is not a version or a file name: ${value}")
        endif()
        set(${prefix}_${name} "${value}" PARENT_SCOPE)
    endforeach()

    # Only the active `local slang_linux_files = {` table is read, from its opening line to the first `}` that starts a
    # line, with its Lua comments removed, so an entry xmake ignores is never checked.
    string(FIND "${text}" "\nlocal slang_linux_files = {" table_start)
    if(table_start EQUAL -1)
        message(FATAL_ERROR "${setup} declares no `local slang_linux_files = {` table")
    endif()
    string(SUBSTRING "${text}" ${table_start} -1 table)
    string(FIND "${table}" "\n}" table_end)
    if(table_end EQUAL -1)
        message(FATAL_ERROR "${setup}: the `slang_linux_files` table has no `}` at the start of a line")
    endif()
    string(SUBSTRING "${table}" 0 ${table_end} table)
    # Block comments, `--[[ ... ]]`, then line comments. A long-bracket comment of another level, `--[==[`, is not
    # read here, so it fails the configure rather than leaving its lines in.
    string(FIND "${table}" "--[[" comment_start)
    while(NOT comment_start EQUAL -1)
        string(SUBSTRING "${table}" ${comment_start} -1 rest)
        string(FIND "${rest}" "]]" comment_length)
        if(comment_length EQUAL -1)
            message(FATAL_ERROR "${setup}: a `--[[` comment of the `slang_linux_files` table has no `]]`")
        endif()
        string(SUBSTRING "${table}" 0 ${comment_start} before)
        math(EXPR after_start "${comment_length} + 2")
        string(SUBSTRING "${rest}" ${after_start} -1 after)
        set(table "${before}${after}")
        string(FIND "${table}" "--[[" comment_start)
    endwhile()
    if(table MATCHES "--\\[=")
        message(FATAL_ERROR "${setup}: the `slang_linux_files` table holds a `--[=` comment, which the CMake build "
                            "does not read")
    endif()
    string(REGEX REPLACE "--[^\n]*" "" table "${table}")
    string(REGEX MATCHALL "{path = \"[^\"]+\",[ \t\r\n]+sha256 = \"[0-9a-f]+\"}" entries "${table}")
    # Every `path = "` of the table is a Slang file, so an entry in another form is counted and fails.
    string(REGEX MATCHALL "path[ \t]*=[ \t]*\"" starts "${table}")
    list(LENGTH entries count)
    list(LENGTH starts expected)
    if(count EQUAL 0 OR NOT count EQUAL expected)
        message(FATAL_ERROR "${setup} lists ${expected} Linux Slang files and ${count} in the form "
                            "`{path = \"...\", sha256 = \"...\"}` the CMake build reads")
    endif()
    set(files "")
    set(has_slangc FALSE)
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "path = \"([^\"]+)\",[ \t\r\n]+sha256 = \"([0-9a-f]+)\"" match "${entry}")
        set(path "${CMAKE_MATCH_1}")
        set(sha256 "${CMAKE_MATCH_2}")
        string(LENGTH "${sha256}" length)
        if(NOT length EQUAL 64)
            message(FATAL_ERROR "${setup}: the hash of ${path} is not a SHA-256: ${sha256}")
        endif()
        if(NOT path MATCHES "^[A-Za-z0-9][A-Za-z0-9._/-]*$" OR path MATCHES "\\.\\.")
            message(FATAL_ERROR "${setup}: ${path} is not a relative path inside the archive")
        endif()
        if(path STREQUAL "bin/slangc")
            set(has_slangc TRUE)
        endif()
        list(APPEND files "${path}|${sha256}")
    endforeach()
    if(NOT has_slangc)
        message(FATAL_ERROR "${setup}: the `slang_linux_files` table lists no bin/slangc")
    endif()
    set(${prefix}_slang_linux_files "${files}" PARENT_SCOPE)
endfunction()

# Fails unless `file` exists and has the SHA-256 `sha256`.
function(starter_slang_check_hash file sha256)
    if(NOT EXISTS "${file}" OR IS_DIRECTORY "${file}")
        message(FATAL_ERROR "Starter: the Slang archive holds no ${file}")
    endif()
    file(SHA256 "${file}" actual)
    if(NOT actual STREQUAL sha256)
        message(FATAL_ERROR "Starter: ${file} checksum mismatch; expected ${sha256}, got ${actual}")
    endif()
endfunction()

# Downloads `url` to `archive`, failing unless its SHA-256 is `sha256`.
function(starter_slang_download url archive sha256)
    get_filename_component(directory "${archive}" DIRECTORY)
    file(MAKE_DIRECTORY "${directory}")
    file(REMOVE "${archive}")
    message(STATUS "Starter: downloading ${url}")
    file(DOWNLOAD "${url}" "${archive}" EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        list(GET status 1 reason)
        file(REMOVE "${archive}")
        message(FATAL_ERROR "Starter: downloading ${url} failed: ${reason}")
    endif()
endfunction()

# Sets <out_var> to the Slang compiler binary of this host (bin/slangc, or bin/slangc.exe on Windows), fetching the
# tree into <build>/_deps first unless the one there is whole, and prints the one status line. The host's archive,
# compiler file and hashes:
#
#   Windows x64     slang-<version>-windows-x86_64.zip   bin/slangc.exe, with the pinned DXC beside it
#   Linux x86-64    slang-<version>-linux-x86_64.zip     every file of the `slang_linux_files` table
#   macOS arm64     slang-<version>-macos-aarch64.zip    bin/slangc
function(starter_slang_fetch setup out_var)
    set(host_system "${CMAKE_HOST_SYSTEM_NAME}")
    string(TOLOWER "${CMAKE_HOST_SYSTEM_PROCESSOR}" host_processor)
    set(dxc FALSE)
    if(host_system STREQUAL "Windows" AND host_processor MATCHES "^(amd64|x86_64)$")
        set(host_archive windows-x86_64)
        set(host_binary bin/slangc.exe)
        set(dxc TRUE)
    elseif(host_system STREQUAL "Linux" AND host_processor MATCHES "^(x86_64|amd64)$")
        set(host_archive linux-x86_64)
        set(host_binary bin/slangc)
    elseif(host_system STREQUAL "Darwin" AND host_processor MATCHES "^(arm64|aarch64)$")
        set(host_archive macos-aarch64)
        set(host_binary bin/slangc)
    else()
        message(FATAL_ERROR "Starter: setup.lua pins no Slang for ${host_system} on ${CMAKE_HOST_SYSTEM_PROCESSOR} "
                            "(Windows x64, Linux x86-64 and macOS arm64 have one): pass -DSTARTER_SLANGC=<path to slangc>.")
    endif()

    starter_slang_read_pins("${setup}" pin)
    if(host_system STREQUAL "Windows")
        set(archive_sha256 "${pin_slang_windows_archive_sha256}")
        set(binary_sha256 "${pin_slang_windows_sha256}")
    elseif(host_system STREQUAL "Linux")
        set(archive_sha256 "${pin_slang_linux_archive_sha256}")
        set(binary_sha256 "")
    else()
        set(archive_sha256 "${pin_slang_macos_archive_sha256}")
        set(binary_sha256 "${pin_slang_sha256}")
    endif()
    # Every file whose hash the host checks, as <path>|<sha256>: Linux's table, or the compiler alone.
    if(host_system STREQUAL "Linux")
        set(checked "${pin_slang_linux_files}")
    else()
        set(checked "${host_binary}|${binary_sha256}")
    endif()

    # One identifier for every value read, so a changed pin, hash or file is a new directory.
    set(pins "")
    foreach(name IN LISTS starter_slang_value_names)
        string(APPEND pins "${name}=${pin_${name}}\n")
    endforeach()
    string(APPEND pins "${pin_slang_linux_files}")
    string(SHA256 id "${pins}")
    string(SUBSTRING "${id}" 0 12 id)
    set(base "${CMAKE_BINARY_DIR}/_deps/starter_slang")
    set(root "${base}-${id}")
    get_filename_component(parent "${base}" DIRECTORY)
    file(GLOB earlier LIST_DIRECTORIES TRUE "${base}-*")
    list(REMOVE_ITEM earlier "${root}")
    if(earlier)
        file(REMOVE_RECURSE ${earlier})
    endif()

    # What the marker records: the archive's hash, and the DXC archive's where DXC is placed beside the compiler.
    set(marker "${root}/.starter-slang-complete")
    set(expected "${archive_sha256}")
    if(dxc)
        string(APPEND expected "\n${pin_dxc_sha256}")
    endif()
    set(dxc_files dxc.exe dxcompiler.dll dxil.dll)

    # The tree counts only while the marker matches and every checked file has its hash, which is cheap to read again.
    # The marker's `<file>=<sha256>` lines of the placed DXC files are read apart from the archive hashes.
    set(whole FALSE)
    if(EXISTS "${marker}" AND NOT IS_DIRECTORY "${marker}")
        file(READ "${marker}" recorded)
        string(REPLACE "\r" "" recorded "${recorded}")
        string(STRIP "${recorded}" recorded)
        string(REGEX REPLACE "\n[a-z.]+=[0-9a-f]+" "" recorded_archives "${recorded}")
        if(recorded_archives STREQUAL expected)
            set(whole TRUE)
            foreach(entry IN LISTS checked)
                string(REPLACE "|" ";" entry "${entry}")
                list(GET entry 0 path)
                list(GET entry 1 sha256)
                if(NOT EXISTS "${root}/${path}" OR IS_DIRECTORY "${root}/${path}")
                    set(whole FALSE)
                else()
                    file(SHA256 "${root}/${path}" actual)
                    if(NOT actual STREQUAL sha256)
                        set(whole FALSE)
                    endif()
                endif()
            endforeach()
            if(dxc)
                # A truncated or overwritten DXC file no longer has the hash it was placed with.
                foreach(file IN LISTS dxc_files)
                    if(NOT recorded MATCHES "\n${file}=([0-9a-f]+)" OR NOT EXISTS "${root}/bin/${file}"
                       OR IS_DIRECTORY "${root}/bin/${file}")
                        set(whole FALSE)
                    else()
                        set(placed_sha256 "${CMAKE_MATCH_1}")
                        file(SHA256 "${root}/bin/${file}" actual)
                        if(NOT actual STREQUAL placed_sha256)
                            set(whole FALSE)
                        endif()
                    endif()
                endforeach()
            elseif(NOT host_system STREQUAL "Windows" AND whole)
                # setup treats a compiler that lost its executable bit as a fault, so this does too: with CMP0109 NEW,
                # which a project of CMake 3.14 or later has, find_program accepts only a file that is executable.
                cmake_policy(SET CMP0109 NEW)
                find_program(slangc_executable NAMES slangc PATHS "${root}/bin" NO_DEFAULT_PATH NO_CACHE)
                if(NOT slangc_executable)
                    set(whole FALSE)
                endif()
            endif()
        endif()
    endif()

    if(whole)
        set(state "already fetched")
    else()
        set(state "fetched")
        set(version "${pin_slang_pin}")
        string(SUBSTRING "${version}" 1 -1 number)
        set(zip "slang-${number}-${host_archive}.zip")
        set(work "${parent}/.starter_slang-${id}-work")
        # The scratch directories of fetches that were interrupted are removed with this one's.
        file(GLOB stale LIST_DIRECTORIES TRUE "${parent}/.starter_slang-*")
        file(REMOVE_RECURSE "${root}" ${stale})
        file(MAKE_DIRECTORY "${work}")
        starter_slang_download(
            "https://github.com/shader-slang/slang/releases/download/${version}/${zip}" "${work}/${zip}"
            "${archive_sha256}")
        # The archive's own entries are at its root (bin/, lib/), and the extraction keeps whatever links it holds: on
        # Linux lib/libslang-compiler.so is one, and the library slangc is linked against, lib/libslang-compiler.so.<pin>,
        # is a file of its own, whose hash is checked below. The mode of an entry is not relied on.
        file(ARCHIVE_EXTRACT INPUT "${work}/${zip}" DESTINATION "${work}/tree")
        foreach(entry IN LISTS checked)
            string(REPLACE "|" ";" entry "${entry}")
            list(GET entry 0 path)
            list(GET entry 1 sha256)
            starter_slang_check_hash("${work}/tree/${path}" "${sha256}")
        endforeach()
        if(NOT host_system STREQUAL "Windows")
            # setup's `cp -Rp` keeps the executable bit of an entry. Here the bit is set on every program of bin/ rather
            # than trusted to the extraction.
            file(GLOB programs "${work}/tree/bin/*")
            foreach(program IN LISTS programs)
                if(NOT IS_DIRECTORY "${program}")
                    file(CHMOD "${program}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
                         WORLD_READ WORLD_EXECUTE)
                endif()
            endforeach()
        endif()
        if(dxc)
            starter_slang_download(
                "https://github.com/microsoft/DirectXShaderCompiler/releases/download/${pin_dxc_pin}/${pin_dxc_archive}"
                "${work}/${pin_dxc_archive}" "${pin_dxc_sha256}")
            file(ARCHIVE_EXTRACT INPUT "${work}/${pin_dxc_archive}" DESTINATION "${work}/dxc")
            foreach(file IN LISTS dxc_files)
                if(NOT EXISTS "${work}/dxc/bin/x64/${file}")
                    message(FATAL_ERROR "Starter: ${pin_dxc_archive} holds no bin/x64/${file}")
                endif()
                file(COPY_FILE "${work}/dxc/bin/x64/${file}" "${work}/tree/bin/${file}")
            endforeach()
        endif()
        # The extraction keeps the archive's own modification times, which are those of the release, so a refetch or a
        # moved pin would leave the compiler older than the shaders already packaged with another one, and the build
        # would not package them again. Touching the compiler and the DXC files makes them newer than any stamp, as
        # setup does with its `os.touch`; TOUCH of file(ARCHIVE_EXTRACT) needs CMake 3.24, above this module's floor.
        file(TOUCH_NOCREATE "${work}/tree/${host_binary}")
        set(recorded_files "")
        if(dxc)
            foreach(file IN LISTS dxc_files)
                file(TOUCH_NOCREATE "${work}/tree/bin/${file}")
                file(SHA256 "${work}/tree/bin/${file}" placed_sha256)
                string(APPEND recorded_files "\n${file}=${placed_sha256}")
            endforeach()
        endif()
        file(RENAME "${work}/tree" "${root}")
        file(REMOVE_RECURSE "${work}")
        file(WRITE "${marker}" "${expected}${recorded_files}\n")
    endif()

    # The one line every configure prints; the download lines above appear only when something is downloaded.
    message(STATUS "Starter: Slang ${pin_slang_pin} ${state} in ${root}/bin")
    # A moved pin must reconfigure.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${setup}")
    set(${out_var} "${root}/${host_binary}" PARENT_SCOPE)
endfunction()

# Sets <out_var> to the compiler the starter packages its shaders with, in this order: the -DSTARTER_SLANGC the user
# named; else the one `xmake setup -P .` placed in <ROJORHI_DIR>/ThirdParty/slang; else, with STARTER_FETCH_SLANG on, the
# pinned one fetched into the build directory; else the configure fails. None of them is written to the cache. A
# relative STARTER_SLANGC is resolved against the top-level source directory, as RojoRHI resolves its directory options,
# and the path passed on is absolute.
function(starter_slang_resolve out_var)
    if(CMAKE_HOST_WIN32)
        set(placed "${ROJORHI_DIR}/ThirdParty/slang/bin/slangc.exe")
    else()
        set(placed "${ROJORHI_DIR}/ThirdParty/slang/bin/slangc")
    endif()
    get_filename_component(placed "${placed}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    set(requested "")
    if(STARTER_SLANGC)
        get_filename_component(requested "${STARTER_SLANGC}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
        # A build directory configured before the fetch existed cached the setup-placed path as the default of this
        # option. That value is the one this module resolves second anyway, so it counts as unset: such a cache neither
        # fails when the file is gone nor needs editing to reach the fetch.
        if(requested STREQUAL placed)
            set(requested "")
        endif()
    endif()
    if(requested)
        if(NOT EXISTS "${requested}" OR IS_DIRECTORY "${requested}")
            message(FATAL_ERROR "STARTER_SLANGC, '${STARTER_SLANGC}', is not an existing file (looked for '${requested}').")
        endif()
        set(${out_var} "${requested}" PARENT_SCOPE)
    elseif(EXISTS "${placed}" AND NOT IS_DIRECTORY "${placed}")
        set(${out_var} "${placed}" PARENT_SCOPE)
    elseif(STARTER_FETCH_SLANG)
        starter_slang_fetch("${ROJORHI_DIR}/xmake/setup.lua" fetched)
        set(${out_var} "${fetched}" PARENT_SCOPE)
    else()
        message(FATAL_ERROR "There is no Slang compiler at '${placed}': run `xmake setup -P .` in RojoRHI/, pass "
                            "-DSTARTER_SLANGC=<path to slangc>, or pass -DSTARTER_FETCH_SLANG=ON to fetch the pinned one.")
    endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND STARTER_SLANG_PRINT_PINS)
    starter_slang_read_pins("${STARTER_SLANG_PRINT_PINS}" pin)
    foreach(name IN LISTS starter_slang_value_names)
        message("${name}=${pin_${name}}")
    endforeach()
    foreach(entry IN LISTS pin_slang_linux_files)
        message("slang_linux_file=${entry}")
    endforeach()
endif()
