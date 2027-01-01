-- Standalone UIKit example for iOS (metal4 backend). Shares 02_Triangle/Triangle.slang and builds no Common targets.
local uikit_dir = os.scriptdir()
local examples_dir = path.directory(uikit_dir)
local component_dir = path.directory(examples_dir)
local thirdparty_dir = path.join(component_dir, "ThirdParty")

-- Assembles <targetdir>/<name>.app beside the binary without xcode.application's provisioning checks.
-- Simulator bundles are signed ad hoc; device bundles stay unsigned.
rule("rojorhi.ios_app_bundle")
    after_build(function (target)
        import("core.project.config")
        local template = target:values("ios.plist_template")
        if type(template) == "table" then
            template = template[1]
        end
        assert(template and os.isfile(template), format("rojorhi.ios_app_bundle: Info.plist template %s is missing", tostring(template)))
        local minver = config.get("target_minver")
        if not minver or minver == "auto" then
            minver = "26.0"
        end
        local simulator = config.get("appledev") == "simulator" or target:is_arch("x86_64", "i386")
        local app_dir = path.join(target:targetdir(), target:name() .. ".app")
        os.tryrm(app_dir)
        os.mkdir(app_dir)
        os.cp(target:targetfile(), path.join(app_dir, target:name()))

        local values = {
            EXECUTABLE = target:name(),
            PLATFORM = simulator and "iPhoneSimulator" or "iPhoneOS",
            MINVER = minver,
        }
        local plist_text = io.readfile(template):gsub("@([%u_]+)@", function (key)
            return assert(values[key], format("rojorhi.ios_app_bundle: unknown placeholder @%s@ in %s", key, template))
        end)
        local plist = path.join(app_dir, "Info.plist")
        io.writefile(plist, plist_text)
        os.execv("plutil", {"-lint", plist})
        io.writefile(path.join(app_dir, "PkgInfo"), "APPL????", {encoding = "binary"})
        if simulator then
            os.execv("codesign", {"--force", "--sign", "-", "--timestamp=none", app_dir})
        end
    end)
rule_end()

local minver = get_config("target_minver")
if not minver or minver == "auto" then
    minver = "26.0"
end
local name = "UIKitTriangle"
target(name)
    set_kind("binary")
    set_toolchains("xcode", {target_minver = minver})
    set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/examples/UIKit")
    add_files("*.cpp", "*.mm")
    add_mxxflags("-fobjc-arc")
    add_frameworks("UIKit", "QuartzCore", "Foundation")
    add_deps("RojoRHI")
    add_rules("rojorhi.slang", "rojorhi.example_layout_probe", "rojorhi.shader_layout", "rojorhi.ios_app_bundle")
    add_files("../02_Triangle/Triangle.slang")
    set_values("example.extra_slang", path.join(examples_dir, "02_Triangle/Triangle.slang"))
    set_values("slang.moduledir", path.join(component_dir, "Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(thirdparty_dir, is_host("windows") and "slang/bin/slangc.exe" or "slang/bin/slangc"))
    set_values("slang.embed", "Shaders.h")
    set_values("slang.layout_probe", path.join("$(builddir)", "rojorhi", name, "LayoutProbe.slang"))
    set_values("slang.layout_namespace", "::")
    set_values("ios.plist_template", path.join(uikit_dir, "Info.plist.in"))
    if is_mode("release") then
        set_policy("build.optimization.lto", true)
    end
target_end()
