-- The starter's build, written as a project outside RojoRHI writes its own: RojoRHI sits in RojoRHI/, a submodule
-- of this project, and this file includes RojoRHI's target file, never RojoRHI's own root xmake.lua.
set_project("Starter")
set_languages("c++23")
add_rules("mode.debug", "mode.release")
includes("RojoRHI/xmake/targets.lua")

target("Starter")
    set_kind("binary")
    add_files("Source/main.cpp")
    add_deps("RojoRHI")

    -- The rule compiles Shaders/Starter.slang against RojoRHI's module and writes Shaders.h, a header holding the
    -- library of the configured backend as rojoRHI::embedded::kStarterLibrary, which main.cpp includes.
    add_rules("rojorhi.slang")
    add_files("Shaders/Starter.slang")
    set_values("slang.moduledir", path.join(os.scriptdir(), "RojoRHI/Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(os.scriptdir(), "RojoRHI/ThirdParty/slang/bin/slangc" .. (is_host("windows") and ".exe" or "")))
    set_values("slang.embed", "Shaders.h")

    -- RojoRHI's Release objects are compiled for link-time optimization, so this target links with it too.
    if is_mode("release") then
        set_policy("build.optimization.lto", true)
    end

    -- main.cpp checks the shader's values on every backend but Null, which runs no shader.
    if is_config("rojorhi_backend", "null") then
        add_defines("STARTER_NULL_BACKEND")
    end

    -- On Windows the D3D12 backend loads the Agility SDK runtime from beside the executable, which this rule stages.
    if is_config("rojorhi_backend", "d3d12") then
        add_rules("rojorhi.d3d12_runtime")
        set_values("rojorhi.thirdparty", path.join(os.scriptdir(), "RojoRHI/ThirdParty"))
    end
target_end()
