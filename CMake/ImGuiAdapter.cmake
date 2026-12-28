# The Dear ImGui adapter, RojoRHIImGui, as xmake/targets.lua declares it: declared only when ROJORHI_IMGUI_TARGET names
# the consumer's ImGui target, whose headers it compiles against. Its one shader, Adapters/ImGui/Shaders/ImGui.slang, is
# packaged and embedded in ImGuiShaders.h, so only a configure that declares the adapter needs Python and a Slang
# compiler. CMakeLists.txt includes this file in its own scope.
if(NOT ROJORHI_IMGUI_TARGET STREQUAL "" AND TARGET "${ROJORHI_IMGUI_TARGET}")
    include("${PROJECT_SOURCE_DIR}/CMake/Slang.cmake")
    include("${PROJECT_SOURCE_DIR}/CMake/EmbedShader.cmake")
    rojorhi_slang_resolve(rojorhi_slangc ROJORHI)
    # Each backend, and vulkan's sets binding, has a directory of its own, so switching ROJORHI_BACKEND or
    # ROJORHI_VULKAN_BINDING in a build directory always reaches an output that no other configuration wrote.
    rojorhi_shader_target(rojorhi_imgui_target)
    set(rojorhi_imgui_metal_args "")
    set(rojorhi_imgui_dir "${CMAKE_CURRENT_BINARY_DIR}/rojorhi/ImGui/${rojorhi_imgui_target}")
    if(ROJORHI_BACKEND STREQUAL "metal4")
        set(rojorhi_imgui_metal_args METAL_SDK "${rojorhi_metal_sdk_name}" METAL_MIN_VERSION "${rojorhi_metal_floor}")
        if(NOT rojorhi_metal_sdk_name STREQUAL "macosx")
            set(rojorhi_imgui_dir "${rojorhi_imgui_dir}-${rojorhi_metal_dir_tag}-${rojorhi_metal_floor}")
        endif()
    endif()
    rojorhi_embed_shader(RojoRHIImGuiShaders
        SLANGC "${rojorhi_slangc}"
        SOURCE "${PROJECT_SOURCE_DIR}/Adapters/ImGui/Shaders/ImGui.slang"
        HEADER "${rojorhi_imgui_dir}/ImGuiShaders.h"
        LIBRARY_DIR "${rojorhi_imgui_dir}/shaders"
        ${rojorhi_imgui_metal_args})

    file(GLOB rojorhi_imgui_sources CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/Adapters/ImGui/Source/*.cpp")
    add_library(RojoRHIImGui STATIC ${rojorhi_imgui_sources})
    add_library(RojoRHI::RojoRHIImGui ALIAS RojoRHIImGui)
    add_dependencies(RojoRHIImGui RojoRHIImGuiShaders)
    set_property(TARGET RojoRHIImGui PROPERTY INCLUDE_DIRECTORIES "")
    target_include_directories(RojoRHIImGui
        PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/Adapters/ImGui/Include>"
        PRIVATE "${PROJECT_SOURCE_DIR}/Adapters/ImGui/Source" "${rojorhi_imgui_dir}")
    rojorhi_target_settings(RojoRHIImGui)
    # As on the library, with MSVC: link-time code generation sees through the aborts of the entries vulkan does not
    # implement. The NDK's Clang, which builds vulkan for Android, takes no /wd flag.
    if(WIN32 AND ROJORHI_BACKEND STREQUAL "vulkan")
        target_compile_options(RojoRHIImGui PRIVATE "$<$<CONFIG:Release>:/wd4702;/wd4722>")
    endif()
    target_link_libraries(RojoRHIImGui PUBLIC RojoRHI "${ROJORHI_IMGUI_TARGET}")
    list(APPEND rojorhi_targets RojoRHIImGui)
elseif(ROJORHI_IMGUI)
    message(FATAL_ERROR "ROJORHI_IMGUI is ON, but ROJORHI_IMGUI_TARGET, '${ROJORHI_IMGUI_TARGET}', names no target: "
                        "declare the Dear ImGui target before adding RojoRHI and name it in ROJORHI_IMGUI_TARGET")
elseif(NOT ROJORHI_IMGUI_TARGET STREQUAL "")
    message(STATUS "RojoRHI: ROJORHI_IMGUI_TARGET, '${ROJORHI_IMGUI_TARGET}', names no target, so there is no "
                   "RojoRHIImGui; declare the target before adding RojoRHI")
endif()
