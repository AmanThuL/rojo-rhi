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

if is_plat("iphoneos") then
    -- xmake omits appledev and target_minver from a package's build hash, so label device and simulator apart and
    -- pass --target=<triple> to Catch2's CMake build (one token so xmake will not deduplicate -target, overriding
    -- xmake's SDK-default -target without -Woverriding-option).
    local ios_simulator = is_config("appledev", "simulator") or is_arch("x86_64", "i386")
    local minver = get_config("target_minver")
    if not minver or minver == "auto" then
        minver = "26.0"
    end
    local arch = get_config("arch") or "arm64"
    local label = (ios_simulator and "ios_sim_" or "ios_dev_") .. minver:gsub("[^%w_]", "_")
    local target = "--target=" .. arch .. "-apple-ios" .. minver .. (ios_simulator and "-simulator" or "")
    add_requires("catch2~" .. label .. " 3.x", {alias = "catch2", configs = {cxflags = target, ldflags = target}})
else
    add_requires("catch2 3.x")
end

-- The adapter's cases need an ImGui target, and a standalone root has none of its own.
rojorhi_imgui_target = "RojoRHIDearImGui"
includes("xmake/imgui.lua")
includes("xmake/setup.lua", "xmake/tasks.lua", "xmake/targets.lua")

-- The examples, opted into with --rojorhi_examples=y; a host never includes them.
includes("Examples/xmake.lua")

-- The standalone measurements, opted into with --rojorhi_measure=y; a host never includes them.
includes("Measure/xmake.lua")
