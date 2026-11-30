# Checks that rojorhi_d3d12_copy_runtime staged the D3D12 runtime beside the consumer's executable, each file on its
# own, and names every one that is missing:
#
#   cmake -DDIRECTORY=<executable dir> -P CheckD3D12Runtime.cmake
cmake_minimum_required(VERSION 3.22.4)

if(NOT DIRECTORY)
    message(FATAL_ERROR "CheckD3D12Runtime.cmake needs -DDIRECTORY=<executable dir>")
endif()
set(missing "")
foreach(file D3D12/D3D12Core.dll D3D12/d3d12SDKLayers.dll d3d10warp.dll)
    if(EXISTS "${DIRECTORY}/${file}")
        message(STATUS "staged: ${DIRECTORY}/${file}")
    else()
        list(APPEND missing "${file}")
    endif()
endforeach()
if(missing)
    list(JOIN missing ", " missing)
    message(FATAL_ERROR "${DIRECTORY} lacks ${missing}")
endif()
