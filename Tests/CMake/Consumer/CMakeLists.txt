# A consumer project of the CMake build, written as a project outside this repository would be: it
# adds a RojoRHI release tree with add_subdirectory and links RojoRHI::RojoRHI. ROJORHI_DIR names
# that tree; the default is the tree this directory sits in, so a copy of the directory taken
# elsewhere passes -DROJORHI_DIR=<tree>. docs/guides/cmake-consumer.md also gives the FetchContent
# form.
cmake_minimum_required(VERSION 3.22.4)
project(RojoRHIConsumer LANGUAGES CXX)

set(ROJORHI_DIR "${CMAKE_CURRENT_LIST_DIR}/../../.." CACHE PATH "A RojoRHI release tree")
set(ROJORHI_BACKEND null CACHE STRING "Backend for RojoRHI")
# A Dear ImGui checkout makes the consumer one with an ImGui target of its own, which it names before it adds RojoRHI,
# and which then links the adapter, RojoRHIImGui.
set(ROJORHI_CONSUMER_IMGUI_DIR "" CACHE PATH "A Dear ImGui checkout; set, the consumer links RojoRHIImGui")
if(ROJORHI_CONSUMER_IMGUI_DIR)
    add_library(ConsumerImGui STATIC
        "${ROJORHI_CONSUMER_IMGUI_DIR}/imgui.cpp" "${ROJORHI_CONSUMER_IMGUI_DIR}/imgui_draw.cpp"
        "${ROJORHI_CONSUMER_IMGUI_DIR}/imgui_tables.cpp" "${ROJORHI_CONSUMER_IMGUI_DIR}/imgui_widgets.cpp")
    target_include_directories(ConsumerImGui PUBLIC "${ROJORHI_CONSUMER_IMGUI_DIR}")
    set(ROJORHI_IMGUI_TARGET ConsumerImGui)
    set(ROJORHI_IMGUI ON)
endif()
add_subdirectory("${ROJORHI_DIR}" rojorhi EXCLUDE_FROM_ALL)

add_executable(RojoRHIConsumer main.cpp)
target_link_libraries(RojoRHIConsumer PRIVATE RojoRHI::RojoRHI)
# On d3d12 the runtime the executable loads, the Agility SDK and WARP, is staged beside it on each build; on any
# other backend the call does nothing.
rojorhi_d3d12_copy_runtime(RojoRHIConsumer)
if(ROJORHI_CONSUMER_IMGUI_DIR)
    target_link_libraries(RojoRHIConsumer PRIVATE RojoRHI::RojoRHIImGui)
    target_compile_definitions(RojoRHIConsumer PRIVATE ROJORHI_CONSUMER_IMGUI)
endif()

# The library's Release objects are compiled for link-time optimization, so the consumer's Release
# target links with it too; that is also what lets a call into the library inline here. OFF builds
# the consumer most projects are, one that never sets the property, which must link and run too.
option(ROJORHI_CONSUMER_IPO "Link the consumer's Release target with link-time optimization" ON)
if(ROJORHI_CONSUMER_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT consumer_ipo LANGUAGES CXX)
    if(consumer_ipo)
        set_property(TARGET RojoRHIConsumer PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    endif()
endif()

enable_testing()
add_test(NAME RojoRHIConsumer COMMAND RojoRHIConsumer)
# On d3d12, the runtime the executable loads must be staged beside it, wherever the generator puts it.
if(ROJORHI_BACKEND STREQUAL "d3d12")
    add_test(NAME RojoRHIConsumerD3D12Runtime
             COMMAND "${CMAKE_COMMAND}" "-DDIRECTORY=$<TARGET_FILE_DIR:RojoRHIConsumer>"
                     -P "${CMAKE_CURRENT_LIST_DIR}/CheckD3D12Runtime.cmake")
endif()
