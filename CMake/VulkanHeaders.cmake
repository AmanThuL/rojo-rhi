# The Vulkan backend's one third-party input for the CMake build: the Vulkan-Headers that xmake/setup.lua pins, as a
# git checkout that holds them under include/. The backend links no Vulkan library and compiles no shader, so the
# headers are all it takes.
#
# The tag and commit are read from xmake/setup.lua, and the checkout is made and checked as `xmake setup` makes and
# checks ThirdParty/vulkan-headers: fetched by commit, at that commit, with no tracked file modified. The CMake build
# includes this file; with the script-mode forms below it prints the pin it reads, or fetches into <base> from another
# repository, which the Tools tests use:
#
#   cmake -DROJORHI_VULKAN_PRINT_PINS=<setup.lua> -P VulkanHeaders.cmake
#   cmake -DROJORHI_VULKAN_FETCH=<base> -DROJORHI_VULKAN_SETUP=<setup.lua> -DROJORHI_VULKAN_REPOSITORY=<url>
#         -P VulkanHeaders.cmake
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cmake_minimum_required(VERSION 3.22.4)
endif()

# Reads xmake/setup.lua's Vulkan-Headers pin into <prefix>_tag and <prefix>_commit. Each is a `local <name> = "<value>"`
# line; any other form fails, so a reformatted setup.lua stops the configure rather than fetching something else.
function(rojorhi_vulkan_read_pins setup prefix)
    file(READ "${setup}" text)
    set(text "\n${text}")
    foreach(name vulkan_headers_tag vulkan_headers_pin)
        string(REGEX MATCHALL "\nlocal ${name} *= *\"[^\"\r\n]*\"" matches "${text}")
        list(LENGTH matches count)
        if(NOT count EQUAL 1)
            message(FATAL_ERROR "${setup} pins no single Vulkan-Headers value as `local ${name} = \"...\"`")
        endif()
        string(REGEX MATCH "\"([^\"]*)\"" quoted "${matches}")
        set(${name} "${CMAKE_MATCH_1}")
    endforeach()
    string(LENGTH "${vulkan_headers_pin}" length)
    if(NOT vulkan_headers_pin MATCHES "^[0-9a-f]+$" OR NOT length EQUAL 40)
        message(FATAL_ERROR "${setup}: vulkan_headers_pin is not a commit: ${vulkan_headers_pin}")
    endif()
    set(${prefix}_tag "${vulkan_headers_tag}" PARENT_SCOPE)
    set(${prefix}_commit "${vulkan_headers_pin}" PARENT_SCOPE)
endfunction()

# Runs git in `directory`, failing with git's own message when it fails, and sets `out_var` to what it printed.
function(rojorhi_vulkan_git directory out_var)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" ${ARGN} RESULT_VARIABLE result
                    OUTPUT_VARIABLE output ERROR_VARIABLE error OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        list(JOIN ARGN " " arguments)
        message(FATAL_ERROR "RojoRHI: `git ${arguments}` in ${directory} failed (${result}): ${error}")
    endif()
    set(${out_var} "${output}" PARENT_SCOPE)
endfunction()

# Removes the directories of earlier pins beside `keep`: those this file names, `<base>-` and 12 lowercase hex digits,
# and nothing else. The build directory's _deps/ is shared with the consumer, whose own directories, such as
# `<base>-src` and `<base>-build` of a FetchContent of the same name, are left alone.
function(rojorhi_vulkan_remove_earlier base keep)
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

# Fetches the commit `setup` pins from `repository` into `<base>-<id>`, where <id> is the start of the commit, unless it
# is there already, and sets `out_var` to that directory. A changed pin is a new directory, so the include path changes
# with it and the build recompiles; the directories of earlier pins are removed. The fetch runs in a staging directory
# that is renamed only once the commit is checked out, so an interrupted fetch is fetched again. Every call checks that
# the directory is at the pinned commit with no tracked file modified, and fails otherwise.
function(rojorhi_vulkan_fetch base setup repository out_var)
    rojorhi_vulkan_read_pins("${setup}" pin)
    find_package(Git QUIET)
    if(NOT GIT_FOUND)
        message(FATAL_ERROR "RojoRHI: fetching the Vulkan headers needs git, which was not found; install it, or set "
                            "ROJORHI_VULKAN_HEADERS_DIR to a Vulkan-Headers checkout")
    endif()
    string(SUBSTRING "${pin_commit}" 0 12 id)
    set(directory "${base}-${id}")
    rojorhi_vulkan_remove_earlier("${base}" "${directory}")

    if(NOT EXISTS "${directory}/.git")
        message(STATUS "RojoRHI: fetching Vulkan-Headers ${pin_tag} from ${repository}")
        set(staging "${base}.fetch")
        file(REMOVE_RECURSE "${staging}" "${directory}")
        file(MAKE_DIRECTORY "${staging}")
        rojorhi_vulkan_git("${staging}" ignored init -q)
        rojorhi_vulkan_git("${staging}" ignored remote add origin "${repository}")
        rojorhi_vulkan_git("${staging}" ignored fetch -q --depth 1 origin "${pin_commit}")
        rojorhi_vulkan_git("${staging}" ignored checkout -q FETCH_HEAD)
        file(RENAME "${staging}" "${directory}")
    endif()

    rojorhi_vulkan_git("${directory}" head rev-parse HEAD)
    if(NOT head STREQUAL pin_commit)
        message(FATAL_ERROR "RojoRHI: ${directory} is at ${head}; expected ${pin_commit}. Delete the directory and "
                            "configure again")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${directory}" diff --quiet HEAD -- RESULT_VARIABLE modified)
    if(NOT modified EQUAL 0)
        message(FATAL_ERROR "RojoRHI: ${directory} has modified files. Delete the directory and configure again")
    endif()
    set(${out_var} "${directory}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE AND ROJORHI_VULKAN_PRINT_PINS)
    rojorhi_vulkan_read_pins("${ROJORHI_VULKAN_PRINT_PINS}" pin)
    message("vulkan_headers_tag=${pin_tag}")
    message("vulkan_headers_pin=${pin_commit}")
endif()
if(CMAKE_SCRIPT_MODE_FILE AND ROJORHI_VULKAN_FETCH)
    rojorhi_vulkan_fetch("${ROJORHI_VULKAN_FETCH}" "${ROJORHI_VULKAN_SETUP}" "${ROJORHI_VULKAN_REPOSITORY}" fetched)
    message("${fetched}")
endif()
