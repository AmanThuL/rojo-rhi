-- Project root for a standalone configure of the RHI component. It carries root settings and one
-- test-only target, RojoRHIDearImGui (xmake/imgui.lua); every other target lives in xmake/targets.lua,
-- which a host project includes instead of this file.
-- xmake resolves a project root to the outermost ancestor holding an xmake.lua, so a configure
-- from inside a host checkout names this directory explicitly: `xmake f -P RojoRHI`.
-- Checked before any call an older xmake lacks; xmake/targets.lua says why 3.0.5 and checks a host.
set_xmakever("3.0.5")
set_project("RojoRHI")
set_languages("c++23")
add_rules("mode.debug", "mode.release")
set_defaultmode("debug")
set_warnings("allextra")
set_policy("build.warning", true)
-- MSVC warnings fail the build; hosted Windows CI is the only MSVC build there is.
if is_plat("windows") then
    add_cxflags("/WX")
end

add_requires("catch2 3.x")

-- The adapter's cases need an ImGui target, and a standalone root has none of its own.
rojorhi_imgui_target = "RojoRHIDearImGui"
includes("xmake/imgui.lua")
includes("xmake/setup.lua", "xmake/tasks.lua", "xmake/targets.lua")

-- The examples, opted into with --rojorhi_examples=y; a host never includes them.
includes("Examples/xmake.lua")

-- The standalone measurements, opted into with --rojorhi_measure=y; a host never includes them.
includes("Measure/xmake.lua")
