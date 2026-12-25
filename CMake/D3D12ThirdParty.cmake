# The D3D12 backend's third-party inputs for the CMake build, laid out as `xmake setup` lays out ThirdParty/:
#
#   agility/include/                      the Agility SDK headers, which shadow the Windows SDK's d3d12.h
#   agility/bin/D3D12Core.dll             the Agility SDK runtime, with its debug layer d3d12SDKLayers.dll
#   warp/bin/d3d10warp.dll                WARP, the software adapter
#   dxc/bin/x64/dxc.exe                   the DXC that compiles the backend's kernels, with dxcompiler.dll, and the
#                                         dxil.dll xmake setup keeps beside them (the pinned DXC validates with its own
#                                         internal validator, so dxil.dll is kept for the layout alone)
#   fidelityfx/include/                   the FidelityFX API headers the upscaler compiles against
#   fidelityfx/bin/amd_fidelityfx_*.dll   its runtime, which the backend loads when present and lists FSR for
#
# The pins and hashes are read from xmake/setup.lua, so the two builds never fetch different files. The CMake build
# includes this file; with the script-mode form below it prints the pins it reads, which the Tools tests compare
# with setup.lua:
#
#   cmake -DROJORHI_D3D12_PRINT_PINS=<setup.lua> -P D3D12ThirdParty.cmake
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cmake_minimum_required(VERSION 3.22.4)
endif()

# Reads xmake/setup.lua's D3D12 pins into <prefix>_agility_pin, _agility_sha256, _warp_pin, _warp_sha256, _dxc_pin,
# _dxc_archive, _dxc_sha256 and _fidelityfx_pin, and its FidelityFX files into <prefix>_fidelityfx_files, a list of
# `<from>|<to>|<sha256>` entries. Each value is a `local <name> = "<value>"` line, and each file a
# `{from = "...", to = "...", sha256 = "..."}` entry whose fields may break across lines; any other form fails, so a
# reformatted setup.lua stops the configure rather than fetching the wrong files.
function(rojorhi_d3d12_read_pins setup prefix)
    file(READ "${setup}" text)
    set(text "\n${text}")
    foreach(name agility_pin agility_sha256 warp_pin warp_sha256 dxc_pin dxc_archive dxc_sha256 fidelityfx_pin)
        string(REGEX MATCHALL "\nlocal ${name} *= *\"[^\"\r\n]*\"" matches "${text}")
        list(LENGTH matches count)
        if(NOT count EQUAL 1)
            message(FATAL_ERROR "${setup} pins no single D3D12 value as `local ${name} = \"...\"`")
        endif()
        string(REGEX MATCH "\"([^\"]*)\"" quoted "${matches}")
        set(value "${CMAKE_MATCH_1}")
        if(name MATCHES "_sha256$" AND NOT value MATCHES "^[0-9a-f]+$")
            message(FATAL_ERROR "${setup}: ${name} is not a SHA-256: ${value}")
        endif()
        string(LENGTH "${value}" length)
        if(name MATCHES "_sha256$" AND NOT length EQUAL 64)
            message(FATAL_ERROR "${setup}: ${name} is not a SHA-256: ${value}")
        endif()
        set(${prefix}_${name} "${value}" PARENT_SCOPE)
    endforeach()

    # Only the active `local fidelityfx_files = {` table is read, from its opening line to the first `}` that starts a
    # line, with its Lua comments removed, so an entry xmake ignores is never fetched.
    string(FIND "${text}" "\nlocal fidelityfx_files = {" table_start)
    if(table_start EQUAL -1)
        message(FATAL_ERROR "${setup} declares no `local fidelityfx_files = {` table")
    endif()
    string(SUBSTRING "${text}" ${table_start} -1 table)
    string(FIND "${table}" "\n}" table_end)
    if(table_end EQUAL -1)
        message(FATAL_ERROR "${setup}: the `fidelityfx_files` table has no `}` at the start of a line")
    endif()
    string(SUBSTRING "${table}" 0 ${table_end} table)
    # Block comments, `--[[ ... ]]`, then line comments. A long-bracket comment of another level, `--[==[`, is not
    # read here, so it fails the configure rather than leaving its lines in.
    string(FIND "${table}" "--[[" comment_start)
    while(NOT comment_start EQUAL -1)
        string(SUBSTRING "${table}" ${comment_start} -1 rest)
        string(FIND "${rest}" "]]" comment_length)
        if(comment_length EQUAL -1)
            message(FATAL_ERROR "${setup}: a `--[[` comment of the `fidelityfx_files` table has no `]]`")
        endif()
        string(SUBSTRING "${table}" 0 ${comment_start} before)
        math(EXPR after_start "${comment_length} + 2")
        string(SUBSTRING "${rest}" ${after_start} -1 after)
        set(table "${before}${after}")
        string(FIND "${table}" "--[[" comment_start)
    endwhile()
    if(table MATCHES "--\\[=")
        message(FATAL_ERROR "${setup}: the `fidelityfx_files` table holds a `--[=` comment, which the CMake build "
                            "does not read")
    endif()
    string(REGEX REPLACE "--[^\n]*" "" table "${table}")
    string(REGEX MATCHALL "{from = \"[^\"]+\", to = \"[^\"]+\",[ \t\r\n]+sha256 = \"[0-9a-f]+\"}" entries "${table}")
    # Every `from = "` of the table is a FidelityFX file, so an entry in another form is counted and fails.
    string(REGEX MATCHALL "from[ \t]*=[ \t]*\"" starts "${table}")
    list(LENGTH entries count)
    list(LENGTH starts expected)
    if(count EQUAL 0 OR NOT count EQUAL expected)
        message(FATAL_ERROR "${setup} lists ${expected} FidelityFX files and ${count} in the form "
                            "`{from = \"...\", to = \"...\", sha256 = \"...\"}` the CMake build reads")
    endif()
    set(files "")
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "from = \"([^\"]+)\", to = \"([^\"]+)\",[ \t\r\n]+sha256 = \"([0-9a-f]+)\"" match "${entry}")
        list(APPEND files "${CMAKE_MATCH_1}|${CMAKE_MATCH_2}|${CMAKE_MATCH_3}")
    endforeach()
    set(${prefix}_fidelityfx_files "${files}" PARENT_SCOPE)
endfunction()

# Downloads `url` to `archive`, failing unless its SHA-256 is `sha256`.
function(rojorhi_d3d12_download url archive sha256)
    get_filename_component(directory "${archive}" DIRECTORY)
    file(MAKE_DIRECTORY "${directory}")
    file(REMOVE "${archive}")
    file(DOWNLOAD "${url}" "${archive}" EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        list(GET status 1 reason)
        file(REMOVE "${archive}")
        message(FATAL_ERROR "RojoRHI: downloading ${url} failed: ${reason}")
    endif()
endfunction()

# Fetches one pinned archive into <root>/<name> unless it already holds it: <name>/.archive-sha256 names the archive's
# SHA-256, as `xmake setup` writes it, and counts only while every kept file exists. Each `<from>|<to>` of the list
# copies the archive's <from> (a file or a directory) into <root>/<name>/<to>, and the licence files at the archive's
# root are kept beside them. The marker is written last, so an interrupted fetch is fetched again.
function(rojorhi_d3d12_fetch_archive root name url sha256 keep)
    set(directory "${root}/${name}")
    set(marker "${directory}/.archive-sha256")
    set(kept TRUE)
    if(EXISTS "${marker}")
        file(READ "${marker}" recorded)
        string(STRIP "${recorded}" recorded)
        if(NOT recorded STREQUAL sha256)
            set(kept FALSE)
        endif()
    else()
        set(kept FALSE)
    endif()
    foreach(pair IN LISTS keep)
        string(REPLACE "|" ";" pair "${pair}")
        list(GET pair 1 to)
        if(NOT EXISTS "${directory}/${to}")
            set(kept FALSE)
        endif()
    endforeach()
    if(kept)
        return()
    endif()

    message(STATUS "RojoRHI: fetching ${url}")
    set(archive "${root}/.download-${name}.zip")
    set(extract "${root}/.extract-${name}")
    rojorhi_d3d12_download("${url}" "${archive}" "${sha256}")
    file(REMOVE_RECURSE "${directory}" "${extract}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${extract}")
    foreach(pair IN LISTS keep)
        string(REPLACE "|" ";" pair "${pair}")
        list(GET pair 0 from)
        list(GET pair 1 to)
        if(NOT EXISTS "${extract}/${from}")
            message(FATAL_ERROR "RojoRHI: ${url} holds no ${from}")
        endif()
        get_filename_component(destination "${directory}/${to}" DIRECTORY)
        file(MAKE_DIRECTORY "${destination}")
        if(IS_DIRECTORY "${extract}/${from}")
            file(COPY "${extract}/${from}/" DESTINATION "${directory}/${to}")
        else()
            file(COPY_FILE "${extract}/${from}" "${directory}/${to}")
        endif()
    endforeach()
    file(GLOB licenses "${extract}/LICENSE*")
    foreach(license IN LISTS licenses)
        file(COPY "${license}" DESTINATION "${directory}")
    endforeach()
    file(REMOVE_RECURSE "${extract}")
    file(REMOVE "${archive}")
    file(WRITE "${marker}" "${sha256}\n")
endfunction()

# Fetches the FidelityFX files into <root>/fidelityfx, each checked by its own SHA-256, unless it already holds them:
# the marker lists each file's hash and kept path, as `xmake setup` writes it. The directory is replaced only once every
# file matched.
function(rojorhi_d3d12_fetch_fidelityfx root pin files)
    set(directory "${root}/fidelityfx")
    set(marker "${directory}/.archive-sha256")
    set(lines "")
    set(kept TRUE)
    foreach(entry IN LISTS files)
        string(REPLACE "|" ";" entry "${entry}")
        list(GET entry 1 to)
        list(GET entry 2 sha256)
        list(APPEND lines "${sha256}  ${to}")
        if(NOT EXISTS "${directory}/${to}")
            set(kept FALSE)
        endif()
    endforeach()
    list(JOIN lines "\n" expected)
    if(kept AND EXISTS "${marker}")
        file(READ "${marker}" recorded)
        string(REPLACE "\r" "" recorded "${recorded}")
        string(STRIP "${recorded}" recorded)
        if(recorded STREQUAL expected)
            return()
        endif()
    endif()

    set(base "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/${pin}")
    message(STATUS "RojoRHI: fetching the FidelityFX SDK ${pin} files from ${base}")
    set(fetch "${root}/.fetch-fidelityfx")
    file(REMOVE_RECURSE "${fetch}")
    foreach(entry IN LISTS files)
        string(REPLACE "|" ";" entry "${entry}")
        list(GET entry 0 from)
        list(GET entry 1 to)
        list(GET entry 2 sha256)
        rojorhi_d3d12_download("${base}/${from}" "${fetch}/${to}" "${sha256}")
    endforeach()
    file(REMOVE_RECURSE "${directory}")
    file(RENAME "${fetch}" "${directory}")
    file(WRITE "${marker}" "${expected}\n")
endfunction()

# Removes the directories of earlier pins beside `keep`: those this file names, `<base>-` and 12 lowercase hex digits,
# and nothing else. The build directory's _deps/ is shared with the consumer, whose own directories, such as
# `<base>-src` and `<base>-build` of a FetchContent of the same name, are left alone.
function(rojorhi_d3d12_remove_earlier base keep)
    get_filename_component(parent "${base}" DIRECTORY)
    get_filename_component(name "${base}" NAME)
    string(REPEAT "[0-9a-f]" 12 id)
    file(GLOB earlier LIST_DIRECTORIES TRUE "${parent}/${name}-*")
    list(FILTER earlier INCLUDE REGEX "/${name}-${id}$")
    list(REMOVE_ITEM earlier "${keep}")
    if(earlier)
        file(REMOVE_RECURSE ${earlier})
    endif()
endfunction()

# Fetches every pin of `setup` into `<base>-<id>`, where <id> is the start of the SHA-256 of every pin and hash, and
# sets `out_var` to that directory: the Agility SDK and WARP NuGet packages, the DXC release archive and the FidelityFX
# files, from the URLs `xmake setup` fetches them from. A changed pin is a new directory, so every include path and
# tool path of the build changes with it and the build recompiles what used the old files, whatever times the archive
# gave them; the directories of earlier pins are removed.
function(rojorhi_d3d12_fetch base setup out_var)
    rojorhi_d3d12_read_pins("${setup}" pin)
    set(pins "")
    foreach(name agility_pin agility_sha256 warp_pin warp_sha256 dxc_pin dxc_archive dxc_sha256 fidelityfx_pin)
        string(APPEND pins "${name}=${pin_${name}}\n")
    endforeach()
    string(APPEND pins "${pin_fidelityfx_files}")
    string(SHA256 id "${pins}")
    string(SUBSTRING "${id}" 0 12 id)
    set(root "${base}-${id}")
    rojorhi_d3d12_remove_earlier("${base}" "${root}")
    set(${out_var} "${root}" PARENT_SCOPE)
    file(MAKE_DIRECTORY "${root}")
    rojorhi_d3d12_fetch_archive("${root}" agility
        "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${pin_agility_pin}/microsoft.direct3d.d3d12.${pin_agility_pin}.nupkg"
        "${pin_agility_sha256}"
        "build/native/include|include;build/native/bin/x64/D3D12Core.dll|bin/D3D12Core.dll;build/native/bin/x64/d3d12SDKLayers.dll|bin/d3d12SDKLayers.dll")
    rojorhi_d3d12_fetch_archive("${root}" warp
        "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.warp/${pin_warp_pin}/microsoft.direct3d.warp.${pin_warp_pin}.nupkg"
        "${pin_warp_sha256}"
        "build/native/bin/x64/d3d10warp.dll|bin/d3d10warp.dll")
    rojorhi_d3d12_fetch_archive("${root}" dxc
        "https://github.com/microsoft/DirectXShaderCompiler/releases/download/${pin_dxc_pin}/${pin_dxc_archive}"
        "${pin_dxc_sha256}"
        "bin/x64/dxc.exe|bin/x64/dxc.exe;bin/x64/dxcompiler.dll|bin/x64/dxcompiler.dll;bin/x64/dxil.dll|bin/x64/dxil.dll")
    rojorhi_d3d12_fetch_fidelityfx("${root}" "${pin_fidelityfx_pin}" "${pin_fidelityfx_files}")
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND ROJORHI_D3D12_PRINT_PINS)
    rojorhi_d3d12_read_pins("${ROJORHI_D3D12_PRINT_PINS}" pin)
    foreach(name agility_pin agility_sha256 warp_pin warp_sha256 dxc_pin dxc_archive dxc_sha256 fidelityfx_pin)
        message("${name}=${pin_${name}}")
    endforeach()
    foreach(entry IN LISTS pin_fidelityfx_files)
        message("fidelityfx_file=${entry}")
    endforeach()
endif()
