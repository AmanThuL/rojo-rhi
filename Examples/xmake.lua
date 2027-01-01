-- The examples: one executable per directory (except UIKit/, built by UIKit/xmake.lua on iOS), each
-- with its own main.cpp and any Slang shaders of its own, sharing the window, overlay, frame loop,
-- camera and math in Common/, the procedural scene in Common/Scene/ and the two-phase occlusion
-- culling in Common/Occlusion/, whose shaders each example opting in below compiles into itself.
-- They build on the metal4, d3d12 and vulkan backends, the last on Windows and Android, with
-- `xmake f --rojorhi_examples=y`. A desktop needs GLFW, which xmake fetches. Android builds each as
-- the shared library of a NativeActivity, which Tools/android_apk.py packages.
option("rojorhi_examples")
    set_default(false)
    set_showmenu(true)
    set_description("Build the examples under Examples/ (metal4, d3d12, or vulkan on Windows and Android; fetches GLFW on a desktop)")
option_end()

-- The Vulkan backend creates a device on Windows and Android, so the examples build on it there.
local vulkan = is_config("rojorhi_backend", "vulkan") and is_plat("windows", "android")
local ios = is_plat("iphoneos") and is_config("rojorhi_backend", "metal4")
if not has_config("rojorhi_examples")
    or not (ios or (not is_plat("iphoneos") and (is_config("rojorhi_backend", "metal4") or is_config("rojorhi_backend", "d3d12") or vulkan))) then
    return
end

local android = is_plat("android")
if not android and not ios then
    add_requires("glfw 3.4")
end

local examples_dir = os.scriptdir()
local component_dir = path.directory(examples_dir)
local thirdparty_dir = path.join(component_dir, "ThirdParty")
local imgui_backends_dir = path.relative(path.join(thirdparty_dir, "imgui/backends"), examples_dir)
-- The NDK's glue between a NativeActivity and a program's own thread.
local glue_dir = path.join(get_config("ndk") or path.join(thirdparty_dir, "android-ndk"), "sources/android/native_app_glue")

if ios then
    -- iOS builds only UIKit/xmake.lua, with no Common targets.
elseif android then
    target("RojoRHIExampleImGuiAndroid")
        set_kind("static")
        set_default(false)
        set_warnings("none")
        add_files(path.join(imgui_backends_dir, "imgui_impl_android.cpp"))
        -- Linked into each example's shared library, as RojoRHIExampleCommon is.
        add_cxflags("-fPIC")
        add_sysincludedirs(imgui_backends_dir, {public = true})
        add_deps(rojorhi_imgui_target)
    target_end()

    target("RojoRHIExampleCommon")
        set_kind("static")
        set_default(false)
        -- Example.cpp is the GLFW window; Android's is Common/Android/.
        add_files("Common/*.cpp|Example.cpp", "Common/Android/*.cpp", "Common/Scene/*.cpp", "Common/Occlusion/*.cpp")
        add_includedirs(".", glue_dir, {public = true})
        -- The NDK's clang warns about the designated initializers that leave fields to their defaults, which the examples
        -- do on purpose, here and below.
        add_cxxflags("-Wno-missing-designated-field-initializers")
        -- Linked into each example's shared library.
        add_cxflags("-fPIC")
        add_deps("RojoRHI", "RojoRHIImGui", "RojoRHIExampleImGuiAndroid")
        add_syslinks("android", "log", {public = true})
    target_end()
else
    target("RojoRHIExampleImGuiGlfw")
        set_kind("static")
        set_default(false)
        set_warnings("none")
        add_files(path.join(imgui_backends_dir, "imgui_impl_glfw.cpp"))
        -- A system include directory, so imgui_impl_glfw.h raises no warning under MSVC /WX in dependants.
        add_sysincludedirs(imgui_backends_dir, {public = true})
        add_deps(rojorhi_imgui_target)
        add_packages("glfw")
    target_end()

    target("RojoRHIExampleCommon")
        set_kind("static")
        set_default(false)
        add_files("Common/*.cpp", "Common/Scene/*.cpp", "Common/Occlusion/*.cpp")
        add_includedirs(".", {public = true})
        add_deps("RojoRHI", "RojoRHIImGui", "RojoRHIExampleImGuiGlfw")
        add_packages("glfw", {public = true})
        if is_plat("macosx") then
            add_frameworks("Cocoa", "QuartzCore", {public = true})
        end
    target_end()
end

-- Writes the layout probe of an example, generated from its own and its shared shaders: every rojoRHI::root<T>() type, copied
-- with its struct text, so a root cannot drift from a hand-kept copy. The probe is not a shader source of the
-- example. The add_orders below runs its before_build ahead of rojorhi.shader_layout's, which reads the probe;
-- add_rules order alone does not decide it. Each build of an example runs only its own probe.
rule("rojorhi.example_layout_probe")
    before_build(function (target)
        import("core.project.config")
        import("lib.detect.find_program")
        local tool = path.join(path.directory(os.scriptdir()), "Tools", "example_layout_probe.py")
        assert(os.isfile(tool), format("rojorhi.example_layout_probe: %s is missing", tool))
        local sources = os.files(path.join(os.scriptdir(), target:name(), "*.slang"))
        -- The shared shaders of an opted-in example (see shared_dirs below) are read for their roots too.
        for _, shared in ipairs(table.wrap(target:values("example.shared_dirs"))) do
            table.join2(sources, os.files(path.join(os.scriptdir(), "Common", shared, "*.slang")))
        end
        for _, extra in ipairs(table.wrap(target:values("example.extra_slang"))) do
            table.insert(sources, extra)
        end
        sources = table.unique(sources)
        table.sort(sources)
        local probe = path.join(config.builddir(), "rojorhi", target:name(), "LayoutProbe.slang")
        -- As in rojorhi.slang: python3, else a Python 3 named python, as python.org installs it on Windows.
        local python_check = {"-c", "import sys; sys.exit(sys.version_info[0] < 3)"}
        local python = find_program("python3", {check = python_check})
                       or find_program("python", {check = python_check})
        if not python then
            os.raise("rojorhi.example_layout_probe: no Python 3 found as python3 or python on PATH")
        end
        local errfile = os.tmpfile()
        local ok = try {function () os.execv(python, table.join({tool, "--out", probe}, sources), {stderr = errfile}); return true end}
        local err = os.isfile(errfile) and io.readfile(errfile) or ""
        os.tryrm(errfile)
        if not ok then
            os.raise("rojorhi.example_layout_probe: %s", err)
        end
    end)

add_orders("rojorhi.example_layout_probe", "rojorhi.shader_layout")

if ios then
    includes("UIKit/xmake.lua")
    return
end

-- Shared Slang under Common/: an example listed here compiles that directory's entry files into its own
-- libraries and Shaders.h, and its layout probe reads their roots. The directory's C++ is built once, in
-- RojoRHIExampleCommon: it takes the loaded libraries from the example and includes no generated header.
local shared_dirs = {
    ["10_OcclusionCulling"] = {"Occlusion"},
    ["12_ComposedFrame"] = {"Occlusion"},
}

for _, dir in ipairs(os.dirs(path.join(examples_dir, "*_*"))) do
    local name = path.filename(dir)
    target(name)
        if android then
            set_kind("shared")
            -- The glue's thread calls the example's main by another name (Common/Android/AndroidWindow.cpp).
            add_defines("main=exampleMain")
            add_cxxflags("-Wno-missing-designated-field-initializers")
            add_files(path.join(glue_dir, "android_native_app_glue.c"), {cflags = "-Wno-unused-parameter"})
            add_shflags("-Wl,-z,max-page-size=16384", {force = true})
        else
            set_kind("binary")
        end
        set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/examples/" .. name)
        add_files(path.join(name, "*.cpp"))
        add_deps("RojoRHIExampleCommon")
        add_rules("rojorhi.slang")
        -- An example whose shaders all live in shared code has no .slang of its own, and add_files warns on no match.
        if #os.files(path.join(examples_dir, name, "*.slang")) > 0 then
            add_files(path.join(name, "*.slang"))
        end
        for _, shared in ipairs(shared_dirs[name] or {}) do
            add_files(path.join("Common", shared, "*.slang"))
        end
        set_values("example.shared_dirs", table.unpack(shared_dirs[name] or {}))
        set_values("slang.moduledir", path.join(component_dir, "Shaders/RojoRHI"))
        set_values("slang.slangc", path.join(thirdparty_dir, is_host("windows") and "slang/bin/slangc.exe" or "slang/bin/slangc"))
        set_values("slang.embed", "Shaders.h")
        -- Every root of the shaders is checked against its C++ twin, a global-scope struct of the same name.
        add_rules("rojorhi.example_layout_probe")
        add_rules("rojorhi.shader_layout")
        set_values("slang.layout_probe", path.join("$(builddir)", "rojorhi", name, "LayoutProbe.slang"))
        set_values("slang.layout_namespace", "::")
        -- The C++ roots keep example::Mat4 where the shaders hold four float4 rows.
        set_values("slang.layout_matrix_type", "example::Mat4")
        set_values("slang.layout_include", "Common/Math.h")
        if is_mode("release") then
            set_policy("build.optimization.lto", true)
        end
        if is_config("rojorhi_backend", "d3d12") then
            add_rules("rojorhi.d3d12_runtime")
            set_values("rojorhi.thirdparty", thirdparty_dir)
            add_defines("WIN32_LEAN_AND_MEAN", "NOMINMAX")
            if is_mode("release") then
                add_cxflags("/wd4702", "/wd4722")
            end
        end
    target_end()
end
