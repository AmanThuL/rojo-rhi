# Fails on a metallib whose header does not state FLOOR as the macOS it targets, naming the library and the
# target found, after removing the library and every .air file beside it, so the next build compiles them again.
# The CMake build runs it in script mode on the kernel library before embedding it:
#
#   cmake -DLIBRARY=<Metal4Kernels.metallib> -DFLOOR=<macOS major.minor> -P Metal4KernelTarget.cmake
#
# A metallib starts with `MTLB`, names its target OS at byte 11, 0x81 for macOS, and holds the version of it at
# bytes 12 to 15, major then minor, little-endian; the bytes are counted from 0. The link takes the version from
# its first AIR file, and one command compiles them all.
cmake_minimum_required(VERSION 3.22.4)

if(NOT LIBRARY OR NOT FLOOR)
    message(FATAL_ERROR "Metal4KernelTarget.cmake needs -DLIBRARY=<metallib> and -DFLOOR=<macOS>")
endif()
file(READ "${LIBRARY}" head LIMIT 16 HEX)
set(target "no metallib header")
# Each byte is two hex digits: 4d544c42 is `MTLB`, byte 11 starts at digit 22 and the version at digit 24.
string(LENGTH "${head}" length)
if(length EQUAL 32 AND head MATCHES "^4d544c42")
    string(SUBSTRING "${head}" 24 2 major_low)
    string(SUBSTRING "${head}" 26 2 major_high)
    string(SUBSTRING "${head}" 28 2 minor_low)
    string(SUBSTRING "${head}" 30 2 minor_high)
    math(EXPR major "0x${major_high}${major_low}")
    math(EXPR minor "0x${minor_high}${minor_low}")
    string(SUBSTRING "${head}" 22 2 system)
    if(system STREQUAL "81")
        set(target "macOS ${major}.${minor}")
    else()
        set(target "OS 0x${system} ${major}.${minor}")
    endif()
endif()
if(NOT target STREQUAL "macOS ${FLOOR}")
    # Left in place, the files are newer than their sources, so no build would compile them again.
    get_filename_component(directory "${LIBRARY}" DIRECTORY)
    file(GLOB airs "${directory}/*.air")
    file(REMOVE "${LIBRARY}" ${airs})
    message(FATAL_ERROR "${LIBRARY} targets ${target}, not macOS ${FLOOR}")
endif()
