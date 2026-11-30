# Stages the D3D12 runtime an executable loads from its own directory, for rojorhi_d3d12_copy_runtime, which runs it
# in script mode on every build of the executable's target:
#
#   cmake -DTHIRDPARTY=<third-party dir> -DDESTINATION=<executable dir> -P D3D12Runtime.cmake
#
# It copies the Agility SDK's D3D12Core.dll and d3d12SDKLayers.dll into <DESTINATION>/D3D12 and WARP's d3d10warp.dll
# into <DESTINATION>, each only when it differs from the staged copy, so a staged file that is missing or out of date
# is replaced on the next build, and an unchanged one is left alone. A missing one of the three fails the build,
# naming it. FidelityFX's loader and upscaler DLLs are optional: each present in the third-party directory is copied,
# and each absent from it is removed from <DESTINATION>, so a loader taken away after the configure is never left
# staged for the backend to load.
cmake_minimum_required(VERSION 3.22.4)

if(NOT THIRDPARTY OR NOT DESTINATION)
    message(FATAL_ERROR "D3D12Runtime.cmake needs -DTHIRDPARTY=<dir> and -DDESTINATION=<dir>")
endif()

function(rojorhi_stage source destination)
    if(NOT EXISTS "${source}")
        message(FATAL_ERROR "${source} is missing, which an executable of the d3d12 backend loads; run `xmake setup` "
                            "for the directory ROJORHI_D3D12_THIRDPARTY_DIR names, or leave it empty and configure "
                            "again to fetch the pins of xmake/setup.lua")
    endif()
    file(MAKE_DIRECTORY "${destination}")
    get_filename_component(name "${source}" NAME)
    file(COPY_FILE "${source}" "${destination}/${name}" ONLY_IF_DIFFERENT)
endfunction()

rojorhi_stage("${THIRDPARTY}/agility/bin/D3D12Core.dll" "${DESTINATION}/D3D12")
rojorhi_stage("${THIRDPARTY}/agility/bin/d3d12SDKLayers.dll" "${DESTINATION}/D3D12")
rojorhi_stage("${THIRDPARTY}/warp/bin/d3d10warp.dll" "${DESTINATION}")
foreach(name amd_fidelityfx_loader_dx12.dll amd_fidelityfx_upscaler_dx12.dll)
    if(EXISTS "${THIRDPARTY}/fidelityfx/bin/${name}")
        rojorhi_stage("${THIRDPARTY}/fidelityfx/bin/${name}" "${DESTINATION}")
    elseif(EXISTS "${DESTINATION}/${name}")
        file(REMOVE "${DESTINATION}/${name}")
    endif()
endforeach()
