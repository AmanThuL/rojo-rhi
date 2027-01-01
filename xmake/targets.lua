-- Every target of the RHI component, includable from this component's own root and from a host
-- project that mounts the component. The file is the component's build interface: a host includes
-- it and nothing else, so project settings, language level and package requires stay declared once
-- per root rather than once per include.
--
-- The shader rules the test targets opt into, and the rule that compiles the Metal 4 backend's own
-- kernels, are part of that interface, so this file includes them rather than leaving a host to
-- remember more includes.
-- The oldest xmake the build relies on: 3.0.5 is the first release with the test option
-- realtime_output these targets pass, after 3.0.4 brought os.cp's copy_if_different and 3.0.3 the
-- detection of Visual Studio 2026; 2.9.8 configured but failed to build. A host includes this file,
-- so the check covers its root as well as the standalone one, which checks first (xmake.lua).
set_xmakever("3.0.5")

includes("slang.lua", "metal.lua", "hlsl.lua", "kernels.lua")

-- Two values a host may set as plain globals before the include, because xmake evaluates an
-- included description script in the same interpreter as the including one:
--
--   rojorhi_thirdparty    directory holding metal-cpp; defaults to <component>/ThirdParty
--   rojorhi_imgui_target  name of the host's Dear ImGui target; absent means no ImGui adapter
--
-- A configure option would be the obvious home for the first, but get_config() still reads nil on
-- the description pass that resolves options, so an option cannot feed add_includedirs without the
-- include directory differing between passes. A global is read the same way on every pass.
--
-- xmake resolves add_files and add_includedirs against the directory of the script that declares
-- them, so every path inside the component is written relative to this file and reads the same
-- under either root. A host's third-party directory is outside the component and arrives absolute,
-- so it is made relative to this script for the same reason.
--
-- The shader rule runs in script scope, where this script's directory is no longer the anchor, so
-- the two values it reads off the target are absolute instead.
local component = ".."
local component_dir = path.directory(os.scriptdir())
local thirdparty_dir = rojorhi_thirdparty and path.absolute(rojorhi_thirdparty)
                       or path.join(component_dir, "ThirdParty")
local thirdparty = path.relative(thirdparty_dir, os.scriptdir())
local imgui_target = rojorhi_imgui_target
-- A tree without Source/Backends/Vulkan offers no vulkan backend: the option lists no such value
-- and a configure that names it fails.
local has_vulkan = os.isdir(path.join(component_dir, "Source/Backends/Vulkan"))
-- Vulkan aggregates set sType first and value-initialize the remaining fields before filling them in.
local vulkan_fileconfig = is_plat("linux", "android") and {cxxflags = "-Wno-missing-field-initializers"} or {}

-- Minimum iOS deployment target for RojoRHI targets when --target_minver is not passed.
-- Calling set_toolchains per target keeps a consumer's own targets unchanged.
local function ios_minimum_version()
    if is_plat("iphoneos") then
        local minver = get_config("target_minver")
        if not minver or minver == "auto" then
            minver = "26.0"
        end
        set_toolchains("xcode", {target_minver = minver})
    end
end

local ios_simulator = is_plat("iphoneos") and (is_config("appledev", "simulator") or is_arch("x86_64", "i386"))

-- The backend compiled into RojoRHI; one backend per build.
-- The default is metal4 on a macOS host except when targeting iOS, and null elsewhere. It is set only once the
-- platform is known: xmake first runs an option's scope without one, and would keep a default set then.
option("rojorhi_backend")
    if is_plat("iphoneos") then
        set_default("null")
    elseif get_config("plat") then
        set_default(is_host("macosx") and "metal4" or "null")
    end
    set_showmenu(true)
    if has_vulkan then
        set_values("null", "metal4", "d3d12", "vulkan")
        set_description("Backend for RojoRHI: metal4 (builds on macOS and iOS only, the default on a macOS host except for iOS), d3d12 (builds on Windows only), vulkan (builds on Windows, x86-64 Linux and Android arm64-v8a or x86_64; no device opens on Linux, and on Android only a sets build opens one) or null (the GPU-free test backend, the default on iOS and off macOS hosts; pass it on a Mac host for other cross-builds)")
    else
        set_values("null", "metal4", "d3d12")
        set_description("Backend for RojoRHI: metal4 (builds on macOS and iOS only, the default on a macOS host except for iOS), d3d12 (builds on Windows only) or null (the GPU-free test backend, the default on iOS and off macOS hosts; pass it on a Mac host for other cross-builds)")
    end
option_end()

option("rojorhi_metal4_counted")
    set_default("icb")
    set_values("icb", "records")
    set_showmenu(true)
    set_description("For tests: how a metal4 build encodes a counted draw after its pass's render encoder opens: icb (an indirect command buffer; the default) or records (vertex-written native indirect records and maxCount native draws)")
option_end()

-- The adapter a d3d12 build creates its device on, and the D3D12 debug features it enables. Both are
-- build configuration, compiled into the backend as defines: the library reads no environment variable.
option("rojorhi_d3d12_adapter")
    set_default("hardware")
    set_values("hardware", "warp")
    set_showmenu(true)
    set_description("Adapter a d3d12 build creates its device on: hardware (the default) or warp (the software rasterizer, for a machine with no GPU)")
option_end()

option("rojorhi_d3d12_debug")
    set_default("mode")
    set_values("mode", "off", "layer", "gbv")
    set_showmenu(true)
    set_description("D3D12 debug features of a d3d12 build: mode (the debug layer and DRED in Debug builds, nothing in Release; the default), off, layer (the debug layer and DRED) or gbv (the debug layer, GPU-based validation and DRED)")
option_end()

if has_vulkan then
    option("rojorhi_vulkan_debug")
        set_default("mode")
        set_values("mode", "off", "layer", "sync")
        set_showmenu(true)
        set_description("Vulkan debug features of a vulkan build: mode (the Khronos validation layer in Debug builds, nothing in Release; the default), off, layer (the validation layer) or sync (the validation layer with synchronization validation)")
    option_end()

    option("rojorhi_vulkan_binding")
        -- The default is sets on Android and heap elsewhere. It is set only once the platform is known: xmake first runs
        -- an option's scope without one, and would keep a default set then. A value a configure or a host names wins.
        if is_plat("android") then
            set_default("sets")
        elseif get_config("plat") then
            set_default("heap")
        end
        set_values("heap", "sets")
        set_showmenu(true)
        set_description("How a vulkan build binds: heap (descriptor heaps and address commands; the default except on Android) or sets (one descriptor set, one VkBuffer per memory object and buffer-plus-offset commands; the default on Android, and a test configuration, not a capability, elsewhere)")
    option_end()

    option("rojorhi_vulkan_features")
        set_default("all")
        set_values("all", "floor")
        set_showmenu(true)
        set_description("For tests: what a vulkan build's devices take of the optional features and extensions: all (what the device reports; the default) or floor (none but presentation's, and each limit at the floor's lowest, as on the smallest Android device; needs rojorhi_vulkan_binding=sets)")
    option_end()
end

-- A test option: every device of a Debug build validates, whatever its DeviceDesc asks for, so a test program that
-- breaks a rule of the reference fails. The test entries then leave out the cases that
-- Tests/forced_validation_exclusions.txt lists. A Release build has no validation tracker, so it refuses the option.
option("rojorhi_force_validation")
    set_default(false)
    set_showmenu(true)
    set_description("For tests, in debug mode only: every RojoRHI device validates, whatever its DeviceDesc asks for (off by default)")
option_end()

-- Release builds use link-time optimization, so a call into the library inlines into its caller:
-- ThinLTO with clang, /GL with /LTCG on MSVC. A host compiles its own Release targets
-- with the same policy for the call to inline into its code; its linker accepts the library's
-- objects either way.
local function release_lto()
    if is_mode("release") then
        set_policy("build.optimization.lto", true)
        if is_plat("windows") then
            add_arflags("/LTCG")
        end
    end
end

-- MSVC's C4702 (unreachable code) fails hosted Windows CI under /WX, and only an MSVC build sees it. clang's
-- -Wunreachable-code finds the same pattern, a FAIL or a return followed by more code, on a Mac. It is a warning here,
-- as every warning is off Windows. The library, the ImGui adapter, the tests and the benchmark harness take it.
local function warn_unreachable()
    add_cxxflags("-Wunreachable-code", "-Wunreachable-code-return", {tools = "clang"})
end

-- Vulkan has abort paths in CommandList::upscale, both Device::tileShape overloads and Queue::mapTiles for non-empty
-- batches. Valid calls require upscalers or sparse resources, which Vulkan cannot create. Device::endCapture also has
-- an abort path, and no valid call can reach it because beginCapture returns Unsupported. On Linux, the swapchain
-- lookup core::coreOf(Swapchain), Swapchain::resize, Swapchain::acquire, Queue::present and Device::destroy(Swapchain)
-- have abort stubs. No swapchain can be created there, so valid programs cannot reach those stubs.
-- Release link-time code generation sees through the aborts, so in an executable that calls the library it finds the
-- code after each such call unreachable (C4702) and a destructor that calls one never returning (C4722), which /WX
-- makes errors. Link-time code generation compiles each object with its own target's flags, so RojoRHI, RojoRHIImGui,
-- RojoRHITests and the development-only RojoRHILtoProbe call this to turn those two warnings off on a vulkan Release
-- build. Every other warning still fails it. RojoRHIDearImGui needs no suppression because it calls no RojoRHI entry
-- that link-time code generation can trace to a stub.
local function unreachable_after_stubs()
    if has_vulkan and is_config("rojorhi_backend", "vulkan") and is_plat("windows") and is_mode("release") then
        add_cxflags("/wd4702", "/wd4722")
    end
end

-- The NDK's clang warns under -Wextra about a designated initializer that leaves fields to their defaults, which the
-- library, the ImGui adapter and the tests do on purpose. An Android build turns that one warning off, and so does a
-- Linux build with GCC, whose name for it is -Wmissing-field-initializers, as CMakeLists.txt does.
local function quiet_designated_initializers()
    if is_plat("android") then
        add_cxxflags("-Wno-missing-designated-field-initializers")
    elseif is_plat("linux") then
        add_cxxflags("-Wno-missing-field-initializers", {tools = {"gcc", "gxx"}})
    end
end

-- An Android program is a shared library the system loads, so the static libraries linked into it are position
-- independent. xmake gives that to a shared target's direct dependencies only.
local function android_position_independent()
    if is_plat("android") then
        add_cxflags("-fPIC")
    end
end

-- How a metal4 build encodes a counted draw after its pass's render encoder opens, as a private define of the calling
-- target. The icb default adds no define.
local function metal4_selection()
    add_options("rojorhi_metal4_counted")
    if is_config("rojorhi_metal4_counted", "records") then
        add_defines("ROJORHI_METAL4_COUNTED_RECORDS")
    end
end

-- The debug features, the binding and the features a vulkan build selects, as private defines of the calling target: the library acts
-- on them, and the Vulkan cases check the device against them. The heap binding adds no define. The debug
-- branches set the value rojorhi.validation on the target when the build enables the Khronos validation layer itself,
-- which an Android build's entries.json reports.
local function vulkan_selection()
    add_options("rojorhi_vulkan_debug", "rojorhi_vulkan_binding", "rojorhi_vulkan_features")
    if is_config("rojorhi_vulkan_binding", "sets") then
        add_defines("ROJORHI_VULKAN_SETS")
    end
    if is_config("rojorhi_vulkan_features", "floor") then
        add_defines("ROJORHI_VULKAN_FEATURES_FLOOR")
    end
    local validation = true
    if is_config("rojorhi_vulkan_debug", "off") then
        add_defines("ROJORHI_VULKAN_DEBUG_OFF")
        validation = false
    elseif is_config("rojorhi_vulkan_debug", "layer") then
        add_defines("ROJORHI_VULKAN_DEBUG_LAYER")
    elseif is_config("rojorhi_vulkan_debug", "sync") then
        add_defines("ROJORHI_VULKAN_DEBUG_SYNC")
    else
        add_defines("ROJORHI_VULKAN_DEBUG_MODE")
        validation = is_mode("debug")
    end
    if validation then
        set_values("rojorhi.validation", true)
    end
end

-- The adapter and debug features a d3d12 build selects, as private defines of the calling target: the
-- library acts on them, and the D3D12 cases check the device against them.
local function d3d12_selection()
    add_options("rojorhi_d3d12_adapter", "rojorhi_d3d12_debug")
    if is_config("rojorhi_d3d12_adapter", "warp") then
        add_defines("ROJORHI_D3D12_ADAPTER_WARP")
    else
        add_defines("ROJORHI_D3D12_ADAPTER_HARDWARE")
    end
    if is_config("rojorhi_d3d12_debug", "off") then
        add_defines("ROJORHI_D3D12_DEBUG_OFF")
    elseif is_config("rojorhi_d3d12_debug", "layer") then
        add_defines("ROJORHI_D3D12_DEBUG_LAYER")
    elseif is_config("rojorhi_d3d12_debug", "gbv") then
        add_defines("ROJORHI_D3D12_DEBUG_GBV")
    else
        add_defines("ROJORHI_D3D12_DEBUG_MODE")
    end
end

-- The DLSS and XeSS SDKs a d3d12 build compiles in, each opted into: off by default, so a default xmake setup fetches
-- neither and the backend refuses both kinds with Unsupported (chapter 12). With an option on, xmake setup fetches that
-- SDK and the build requires it. FidelityFX's headers are always required.
option("rojorhi_dlss")
    set_default(false)
    set_showmenu(true)
    set_description("Compile NVIDIA DLSS into a d3d12 build: xmake setup then fetches the DLSS SDK, under NVIDIA's licence (off by default)")
option_end()

option("rojorhi_xess")
    set_default(false)
    set_showmenu(true)
    set_description("Compile Intel XeSS into a d3d12 build: xmake setup then fetches the XeSS SDK, under Intel's licence (off by default)")
option_end()

-- The defines and system include directories of the upscaler SDKs; a target that compiles against the backend's upscaler
-- declarations calls this for the same ones the backend has.
local function d3d12_upscalers()
    add_options("rojorhi_dlss", "rojorhi_xess")
    add_sysincludedirs(path.join(thirdparty, "agility/include"), path.join(thirdparty, "fidelityfx/include"))
    if has_config("rojorhi_dlss") then
        add_sysincludedirs(path.join(thirdparty, "dlss/include"))
        add_defines("ROJORHI_D3D12_DLSS")
    end
    if has_config("rojorhi_xess") then
        add_sysincludedirs(path.join(thirdparty, "xess/include"))
        add_defines("ROJORHI_D3D12_XESS")
    end
end

-- The D3D12 runtime an executable loads from its own directory, copied there after each build:
-- the Agility SDK's D3D12Core.dll and d3d12SDKLayers.dll into D3D12/, and WARP's d3d10warp.dll
-- beside the executable. The FidelityFX loader and upscaler DLLs, and the DLSS and XeSS runtimes
-- of a build that opted into them, are copied only when the third-party directory holds them: the
-- backend lists each upscaler only when its runtime loads, so their absence is a supported state. An executable adds the rule and sets the value rojorhi.thirdparty
-- to the absolute third-party directory setup fills; a host does the same for its own executable.
rule("rojorhi.d3d12_runtime")
    after_build(function (target)
        local thirdparty = target:values("rojorhi.thirdparty")
        if type(thirdparty) == "table" then
            thirdparty = thirdparty[1]
        end
        assert(thirdparty, format("%s adds rojorhi.d3d12_runtime without setting rojorhi.thirdparty", target:name()))
        local function copy(source, destination_dir, required)
            if not os.isfile(source) then
                if required then
                    raise("%s is missing; run xmake setup", source)
                end
                return
            end
            -- Compared by content, not time, so a pin moved to an older version is copied too.
            os.mkdir(destination_dir)
            os.cp(source, path.join(destination_dir, path.filename(source)), {copy_if_different = true})
        end
        local targetdir = target:targetdir()
        copy(path.join(thirdparty, "agility", "bin", "D3D12Core.dll"), path.join(targetdir, "D3D12"), true)
        copy(path.join(thirdparty, "agility", "bin", "d3d12SDKLayers.dll"), path.join(targetdir, "D3D12"), true)
        copy(path.join(thirdparty, "warp", "bin", "d3d10warp.dll"), targetdir, true)
        copy(path.join(thirdparty, "fidelityfx", "bin", "amd_fidelityfx_loader_dx12.dll"), targetdir, false)
        copy(path.join(thirdparty, "fidelityfx", "bin", "amd_fidelityfx_upscaler_dx12.dll"), targetdir, false)
        if has_config("rojorhi_dlss") then
            copy(path.join(thirdparty, "dlss", "bin", "nvngx_dlss.dll"), targetdir, false)
        else
            -- An earlier configure with the option on staged the DLL; a build without it must not leave it to be shipped.
            os.tryrm(path.join(targetdir, "nvngx_dlss.dll"))
        end
        if has_config("rojorhi_xess") then
            copy(path.join(thirdparty, "xess", "bin", "libxess.dll"), targetdir, false)
        else
            -- An earlier configure with the option on staged the DLL; a build without it must not leave it to be shipped.
            os.tryrm(path.join(targetdir, "libxess.dll"))
        end
    end)
rule_end()

-- The one metal-cpp implementation unit: it emits the Objective-C class and selector tables every
-- metal-cpp caller links against, so a binary links exactly one copy. The frameworks are public so a
-- binary linking the backend gets them.
if is_plat("macosx", "iphoneos") then
    target("RojoRHIMetalCpp")
        set_kind("static")
        set_default(false)
        ios_minimum_version()
        release_lto()
        add_files(path.join(component, "Source/Backends/Metal4/MetalCpp/MetalCppImpl.cpp"))
        add_includedirs(path.join(thirdparty, "metal-cpp"))
        if ios_simulator then
            add_frameworks("Metal", "QuartzCore", "Foundation", {public = true})
        else
            add_frameworks("Metal", "MetalFX", "QuartzCore", "Foundation", {public = true})
        end
end

target("RojoRHI")
    set_kind("static")
    if has_vulkan then
        set_values("rojorhi.has_vulkan", "y")
    end
    warn_unreachable()
    quiet_designated_initializers()
    android_position_independent()
    ios_minimum_version()
    unreachable_after_stubs()
    add_options("rojorhi_backend", "rojorhi_force_validation")
    if has_config("rojorhi_force_validation") then
        add_defines("ROJORHI_FORCE_VALIDATION")
    end
    release_lto()
    add_files(path.join(component, "Source/Base/**.cpp"))
    add_files(path.join(component, "Source/Core/**.cpp"))
    if is_config("rojorhi_backend", "metal4") then
        add_files(path.join(component, "Source/Backends/Metal4/*.cpp"))
        -- The backend's kernels, compiled into a library its sources embed; only this backend needs the Metal toolchain.
        add_rules("rojorhi.metal4_kernels")
        add_files(path.join(component, "Source/Backends/Metal4/Kernels/*.metal"))
        add_includedirs(path.join(thirdparty, "metal-cpp"))
        metal4_selection()
        if is_plat("macosx", "iphoneos") then
            add_deps("RojoRHIMetalCpp")
            add_frameworks("CoreGraphics", {public = true})
        end
    elseif is_config("rojorhi_backend", "d3d12") then
        add_files(path.join(component, "Source/Backends/D3D12/*.cpp"))
        -- The backend's kernels, compiled into DXIL its sources embed by the DXC `xmake setup` fetches.
        add_rules("rojorhi.d3d12_kernels")
        add_files(path.join(component, "Source/Backends/D3D12/Kernels/*.hlsl"))
        set_values("rojorhi.dxc", path.join(thirdparty_dir, "dxc/bin/x64/dxc.exe"))
        -- System includes, so the Agility headers shadow the Windows SDK's older d3d12.h and /external:W0 covers them and
        -- the FidelityFX, NGX and XeSS headers the upscalers compile against; their runtimes load beside the executable.
        d3d12_upscalers()
        add_defines("WIN32_LEAN_AND_MEAN", "NOMINMAX")
        d3d12_selection()
        -- NGX, the DLSS SDK's API, is a static library that finds the driver's NGX core at run time; the executable links
        -- the variant built for its C runtime, which on_config picks.
        if has_config("rojorhi_dlss") then
            add_linkdirs(path.join(thirdparty, "dlss/lib"), {public = true})
            -- advapi32 for the registry reads with which NGX finds the driver's NGX core.
            add_syslinks("advapi32", {public = true})
            set_values("rojorhi.dlss", true)
        end
        set_values("rojorhi.thirdparty", thirdparty_dir)
        -- user32 for IsWindow, the surface check; shell32 and ole32 for the Program Files folder the PIX capturer is found under.
        add_syslinks("d3d12", "dxgi", "dxguid", "user32", "shell32", "ole32", {public = true})
    elseif has_vulkan and is_config("rojorhi_backend", "vulkan") then
        add_files(path.join(component, "Source/Backends/Vulkan/*.cpp"), vulkan_fileconfig)
        if not is_config("rojorhi_vulkan_binding", "sets") then
            remove_files(path.join(component, "Source/Backends/Vulkan/VulkanBlocks.cpp"),
                         path.join(component, "Source/Backends/Vulkan/VulkanSets.cpp"))
        end
        -- A system include, so compiler warnings exclude the pinned Vulkan headers `xmake setup` fetches.
        -- The backend loads Vulkan at run time.
        add_sysincludedirs(path.join(thirdparty, "vulkan-headers/include"))
        vulkan_selection()
        if is_plat("windows") then
            add_defines("WIN32_LEAN_AND_MEAN", "NOMINMAX")
            add_syslinks("user32", {public = true})
        elseif is_plat("linux") then
            add_syslinks("dl", {public = true})
        end
    -- The Null backend directory holds no source until a part adds one, and xmake warns on an empty glob.
    elseif #os.files(path.join(component_dir, "Source/Backends/Null/*.cpp")) > 0 then
        add_files(path.join(component, "Source/Backends/Null/*.cpp"))
    end
    add_includedirs(path.join(component, "Include"), {public = true})
    add_includedirs(path.join(component, "Source"))
    on_config(function (target)
        assert(not has_config("rojorhi_force_validation") or is_mode("debug"),
               format("rojorhi_force_validation=y configures in debug mode only, not %s: only a debug build has the validation "
                      .. "tracker; pass -m debug or --rojorhi_force_validation=n", tostring(get_config("mode"))))
        local backend = get_config("rojorhi_backend")
        if backend == "metal4" then
            assert(target:is_plat("macosx", "iphoneos"),
                   format("rojorhi_backend=metal4 builds on macOS and iOS only; this platform is %s, so use null", target:plat()))
        elseif backend == "d3d12" then
            assert(target:is_plat("windows"), format("rojorhi_backend=d3d12 builds on Windows only; this platform is %s, so use null", target:plat()))
        elseif backend == "vulkan" and target:values("rojorhi.has_vulkan") then
            assert(target:is_plat("windows") or (target:is_plat("linux") and target:is_arch("x86_64"))
                   or (target:is_plat("android") and target:is_arch("arm64-v8a", "x86_64")),
                   format("rojorhi_backend=vulkan builds on Windows, x86-64 Linux and Android arm64-v8a or x86_64 "
                          .. "(no device opens on Linux, and on Android only a sets build opens one); this is %s %s, so use null",
                          target:plat(), target:arch()))
            assert(get_config("rojorhi_vulkan_features") ~= "floor" or get_config("rojorhi_vulkan_binding") == "sets",
                   "rojorhi_vulkan_features=floor needs rojorhi_vulkan_binding=sets: the heap binding's floor requires what floor clears")
        else
            local values = target:values("rojorhi.has_vulkan") and "null, metal4, d3d12 and vulkan" or "null, metal4 and d3d12"
            assert(backend == "null", format("rojorhi_backend=%s is not a backend; the values are %s", tostring(backend), values))
        end
        if target:values("rojorhi.dlss") then
            -- The NGX variants: _s for the static C runtime (cl's default), _d for the dynamic one, _dbg for its debug build.
            local runtime = target:runtimes() or "MT"
            local variants = {MT = "nvsdk_ngx_s", MTd = "nvsdk_ngx_s_dbg", MD = "nvsdk_ngx_d", MDd = "nvsdk_ngx_d_dbg"}
            local ngx = variants[runtime]
            assert(ngx, format("the C runtime %s has no NGX library; the runtimes are MT, MTd, MD and MDd", tostring(runtime)))
            target:add("links", ngx, {public = true})
        end
    end)
    -- An SDK the build opted into must be there before anything compiles against it: xmake setup, run after the configure
    -- that turned its option on, fetches it.
    before_build(function (target)
        local thirdparty = target:values("rojorhi.thirdparty")
        if type(thirdparty) == "table" then
            thirdparty = thirdparty[1]
        end
        for _, sdk in ipairs({{option = "rojorhi_dlss", file = "dlss/include/nvsdk_ngx.h"}, {option = "rojorhi_xess", file = "xess/include/xess/xess_d3d12.h"}}) do
            if get_config("rojorhi_backend") == "d3d12" and has_config(sdk.option) then
                assert(os.isfile(path.join(thirdparty, sdk.file)),
                       format("--%s=y needs %s; run xmake setup after the configure that turned it on", sdk.option, path.join(thirdparty, sdk.file)))
            end
        end
    end)

-- The backend-neutral Dear ImGui renderer, written against the public interface alone, so it builds with whichever
-- backend RojoRHI was configured for. It is declared only when the host names its ImGui target, whose headers it compiles
-- against, and a host's plain build then builds it.
-- Its shader library embeds into its sources through the slang rule; its own target directory keeps its Shaders/ apart
-- from the test binary's.
if imgui_target then
    target("RojoRHIImGui")
        set_kind("static")
        warn_unreachable()
        quiet_designated_initializers()
        android_position_independent()
        ios_minimum_version()
        unreachable_after_stubs()
        release_lto()
        set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/rojorhi-imgui")
        add_files(path.join(component, "Adapters/ImGui/Source/*.cpp"))
        add_includedirs(path.join(component, "Adapters/ImGui/Include"), {public = true})
        add_includedirs(path.join(component, "Adapters/ImGui/Source"))
        add_deps("RojoRHI", imgui_target)
        add_rules("rojorhi.slang")
        set_values("slang.moduledir", path.join(component_dir, "Shaders/RojoRHI"))
        set_values("slang.slangc", path.join(thirdparty_dir, is_host("windows") and "slang/bin/slangc.exe"
                                                             or "slang/bin/slangc"))
        set_values("slang.embed", "ImGuiShaders.h")
        add_files(path.join(component, "Adapters/ImGui/Shaders/ImGui.slang"))
end

target("RojoRHITests")
    set_kind("binary")
    warn_unreachable()
    quiet_designated_initializers()
    ios_minimum_version()
    set_default(false)
    set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/rojorhi-test")
    add_files(path.join(component, "Tests/*.cpp"))
    local contract_left_out = {}
    local conformance_left_out = {}
    if is_config("rojorhi_backend", "d3d12") then
        -- WARP+GBV: WARP never completes a FidelityFX upscale dispatch under GPU-based validation, while the debug layer alone
        -- runs it, so the two files whose cases submit upscales are left out of that configuration and every other one runs
        -- them.
        if is_config("rojorhi_d3d12_adapter", "warp") and is_config("rojorhi_d3d12_debug", "gbv") then
            table.insert(contract_left_out, "UpscalerTests.cpp")
            table.insert(conformance_left_out, "UpscaleConformanceTests.cpp")
        end
        -- A renamed or deleted file must leave the lists too, so on_config fails on a name that matches no file. The check
        -- runs in script scope, the only scope that can fail a configuration, so the values travel absolute.
        local left_out = {}
        for _, name in ipairs(contract_left_out) do
            table.insert(left_out, path.join(component_dir, "Tests/Contract", name))
        end
        for _, name in ipairs(conformance_left_out) do
            table.insert(left_out, path.join(component_dir, "Tests/Conformance", name))
        end
        set_values("rojorhi.d3d12_left_out", left_out)
        on_config(function (target)
            for _, file in ipairs(table.wrap(target:values("rojorhi.d3d12_left_out"))) do
                assert(os.isfile(file), format("the d3d12 build leaves out %s, which does not exist; remove or rename the entry", file))
            end
        end)
    end
    for _, file in ipairs(os.files(path.join(component_dir, "Tests/Contract/*.cpp"))) do
        if not table.contains(contract_left_out, path.filename(file)) then
            add_files(path.join(component, "Tests/Contract", path.filename(file)))
        end
    end
    add_files(path.join(component, "Tests/Support/*.cpp"))
    -- The conformance directory may hold no source, and a glob that matches nothing makes xmake warn, so each file is added.
    for _, file in ipairs(os.files(path.join(component_dir, "Tests/Conformance/*.cpp"))) do
        if not table.contains(conformance_left_out, path.filename(file)) then
            add_files(path.join(component, "Tests/Conformance", path.filename(file)))
        end
    end
    -- Libraries an earlier release packaged, which the cases read where the source tree keeps them. Android and iOS
    -- binaries have no host source tree assumption: Fixtures/ sits beside the binary.
    if is_plat("android", "iphoneos") then
        add_defines('ROJORHI_TEST_FIXTURES="Fixtures"')
    else
        add_defines(format('ROJORHI_TEST_FIXTURES="%s"', path.unix(path.join(component_dir, "Tests/Fixtures"))))
    end
    -- The shader library cases name the configured backend's container, which EmbeddedShaders.h holds.
    if is_config("rojorhi_backend", "metal4") then
        add_defines("ROJORHI_TEST_BACKEND_METAL4")
        metal4_selection()
    elseif is_config("rojorhi_backend", "d3d12") then
        add_defines("ROJORHI_TEST_BACKEND_D3D12")
    elseif has_vulkan and is_config("rojorhi_backend", "vulkan") then
        add_defines("ROJORHI_TEST_BACKEND_VULKAN")
        vulkan_selection()
    else
        add_defines("ROJORHI_TEST_BACKEND_NULL")
    end
    -- Core and Null cases test the core through the Null backend, which never ships, so they build only with it.
    if is_config("rojorhi_backend", "null") then
        add_files(path.join(component, "Tests/Core/*.cpp"))
        add_files(path.join(component, "Tests/Null/*.cpp"))
        add_files(path.join(component, "Tests/Support/Null/*.cpp"))
    end
    -- Metal 4 cases may reach the backend's private headers and metal-cpp.
    if is_config("rojorhi_backend", "metal4") then
        if #os.files(path.join(component_dir, "Tests/Metal4/*.cpp")) > 0 then
            add_files(path.join(component, "Tests/Metal4/*.cpp"))
        end
        add_files(path.join(component, "Tests/Support/Metal4/*.cpp"))
        add_includedirs(path.join(component, "Source/Backends/Metal4"))
        add_includedirs(path.join(thirdparty, "metal-cpp"))
    end
    -- D3D12 cases may reach the backend's private headers and the Agility headers; the executable loads the runtime
    -- the rule copies beside it.
    if is_config("rojorhi_backend", "d3d12") then
        if #os.files(path.join(component_dir, "Tests/D3D12/*.cpp")) > 0 then
            add_files(path.join(component, "Tests/D3D12/*.cpp"))
        end
        add_files(path.join(component, "Tests/Support/D3D12/*.cpp"))
        add_files(path.join(component, "Tests/Support/Windows/WindowsSurface.cpp"))
        add_includedirs(path.join(component, "Source/Backends/D3D12"))
        add_defines("WIN32_LEAN_AND_MEAN", "NOMINMAX")
        d3d12_selection()
        d3d12_upscalers()
        add_rules("rojorhi.d3d12_runtime")
        set_values("rojorhi.thirdparty", thirdparty_dir)
    end
    -- Vulkan cases may reach the backend's private headers and the pinned Vulkan headers. An abort ends the process
    -- with a message on stderr, never a modal dialog, as on d3d12.
    if has_vulkan and is_config("rojorhi_backend", "vulkan") then
        -- VulkanNativeHandlesTests.cpp and VulkanPresentCostTests.cpp register their cases on Windows only,
        -- VulkanSwapchainTests.cpp where the backend presents, on Windows and Android.
        if #os.files(path.join(component_dir, "Tests/Vulkan/*.cpp")) > 0 then
            add_files(path.join(component, "Tests/Vulkan/*.cpp"), vulkan_fileconfig)
            if not is_config("rojorhi_vulkan_binding", "sets") then
                remove_files(path.join(component, "Tests/Vulkan/VulkanBlockTests.cpp"),
                             path.join(component, "Tests/Vulkan/VulkanSetsTests.cpp"))
            else
                -- A sets build has no descriptor heap.
                remove_files(path.join(component, "Tests/Vulkan/VulkanDescriptorHeapTests.cpp"))
            end
        end
        add_files(path.join(component, "Tests/Support/Vulkan/*.cpp"))
        add_includedirs(path.join(component, "Source/Backends/Vulkan"))
        if is_plat("windows") then
            add_files(path.join(component, "Tests/Support/D3D12/D3D12NoDialog.cpp"))
            add_files(path.join(component, "Tests/Support/Windows/WindowsSurface.cpp"))
            add_defines("WIN32_LEAN_AND_MEAN", "NOMINMAX")
        elseif is_plat("android") then
            -- A test surface is the window of an AImageReader (libmediandk), which a binary with no activity can make;
            -- libandroid holds the references on it. Only the test binary links them: the library calls neither.
            add_files(path.join(component, "Tests/Support/Android/AndroidSurface.cpp"))
            add_syslinks("mediandk", "android")
        end
        add_sysincludedirs(path.join(thirdparty, "vulkan-headers/include"))
    end
    -- The ImGui adapter's cases, with its private headers for the frame-buffer cases, exist when a host ImGui target does.
    if imgui_target then
        if #os.files(path.join(component_dir, "Tests/ImGui/*.cpp")) > 0 then
            add_files(path.join(component, "Tests/ImGui/*.cpp"))
        end
        add_includedirs(path.join(component, "Adapters/ImGui/Source"))
        add_deps("RojoRHIImGui")
    end
    add_includedirs(path.join(component, "Source"))
    add_includedirs(path.join(component, "Tests"))
    add_deps("RojoRHI")
    add_packages("catch2")
    release_lto()
    -- The tests use the standard tmpfile and getenv, which the MSVC runtime marks as deprecated.
    if is_plat("windows") then
        add_defines("_CRT_SECURE_NO_WARNINGS")
    end
    unreachable_after_stubs()
    -- On the Null backend every case that needs a GPU skips at its first line, and Release link-time code generation sees
    -- that the code after the skip is unreachable (C4702).
    if is_config("rojorhi_backend", "null") and is_plat("windows") and is_mode("release") then
        add_cxflags("/wd4702")
    end
    if is_config("rojorhi_backend", "metal4") then
        if ios_simulator then
            -- The iOS simulator has no Metal 4 device, so register only entries that open no device.
            add_tests("nodevice", {runargs = {"-#", "[#Metal4PlatformTests]"}, runenvs = {MTL_DEBUG_LAYER = "1"}, realtime_output = true})
        else
            -- Every Metal 4 entry runs under the Metal validation layer, from the test directory. The [capture] cases arm the
            -- capture manager, so they run in their own entry, with MTL_CAPTURE_ENABLED set.
            local layer = {MTL_DEBUG_LAYER = "1"}
            add_tests("contract", {runargs = {"[contract]~[death]~[capture],[metal4]~[death]~[capture]"}, runenvs = layer, realtime_output = true})
            add_tests("capture", {runargs = {"[capture]"}, runenvs = {MTL_DEBUG_LAYER = "1", MTL_CAPTURE_ENABLED = "1"}, realtime_output = true})
            -- Each case spawns this executable again, so keep Catch2's summary in the log and bound a hang.
            add_tests("death", {runargs = {"[death]"}, runenvs = layer, realtime_output = true, run_timeout = 300000})
            -- T1 runs its cases in declaration order, the order its files register them in, so a run repeats exactly.
            add_tests("conformance", {runargs = {"[conformance]", "--order", "decl"}, runenvs = layer, realtime_output = true})
            if imgui_target then
                add_tests("imgui", {runargs = {"[imgui]"}, runenvs = layer, realtime_output = true})
            end
        end
    elseif is_config("rojorhi_backend", "d3d12") then
        -- contract runs the shared and [d3d12] cases without the death and capture ones, death runs every death case,
        -- and conformance runs the [conformance] cases. The [capture] cases load the PIX GPU capturer where it is
        -- installed, after which every device of the process reports the capturer's debug-layer messages, so they run
        -- in their own entry.
        add_tests("contract", {runargs = {"[contract]~[death]~[capture],[d3d12]~[death]~[capture]"}, realtime_output = true})
        add_tests("capture", {runargs = {"[capture]"}, realtime_output = true})
        -- Each case spawns this executable again, so keep Catch2's summary in the log and bound a hang. Each child creates
        -- a device, and under GPU-based validation on hardware the entry takes about ten minutes, so the bound is thirty.
        add_tests("death", {runargs = {"[death]"}, realtime_output = true, run_timeout = 1800000})
        add_tests("conformance", {runargs = {"[conformance]", "--order", "decl"}, realtime_output = true})
        if imgui_target then
            add_tests("imgui", {runargs = {"[imgui]"}, realtime_output = true})
        end
    elseif has_vulkan and is_config("rojorhi_backend", "vulkan") then
        -- The cases that open no device: all a Linux build runs, and an Android build registers them beside the rest.
        if is_plat("linux", "android") then
            local vulkan_nodevice = table.concat({
                "[#VulkanFloorTests]", "[#VulkanMemoryTests]", "[#VulkanDescriptorHeapTests]",
                "[#VulkanPipelineCacheTests]", "[#VulkanQueryTests]", "[#VulkanShaderLibraryTests]",
                "[#VulkanTimestampTests]", "[#VulkanPlatformTests]",
                "colorWriteMask always maps RGB9E5Float to all four bits and preserves other formats' masks",
                "buffer-to-image address copies require absolute texel-block alignment",
                "Gpu heaps require a memory type shared by buffers and every floor image format",
                "Vulkan maps sampler filters and every address mode",
                "Vulkan sampler defaults and explicit fields map to native values",
                "Vulkan maps the BC3 to BC7*",
                "Vulkan refuses an image whose size exceeds maxResourceSize",
                "Vulkan maps every attachment load and store operation",
                "Vulkan chooses the clear value member by color format class",
                "Vulkan maps every direct draw topology and index type",
                "Vulkan moves the viewport origin to the bottom and flips its height",
                "Vulkan attachment views name one mip and one layer with the attachment aspects",
                "the Vulkan debug messenger skips formatting and emission for a dropped loader message",
            }, ",")
            if is_config("rojorhi_vulkan_binding", "sets") then
                vulkan_nodevice = vulkan_nodevice .. ",[#VulkanBlockTests]"
            end
            add_tests("nodevice", {runargs = {"-#", vulkan_nodevice}, realtime_output = true})
        end
        -- No RojoRHI device opens on Linux, so it registers none of these.
        if not is_plat("linux") then
            -- On Windows the Vulkan loader is asked to keep the driver and layer libraries loaded when an instance is
            -- destroyed. That unloading them causes rare access violations early in a new device's life is a
            -- hypothesis, not a finding. A hook asks before each test, because runenvs on an entry drops the PATH xmake
            -- computes, and xmake test joins the target's runenv to a value the parent already has.
            if is_plat("windows") then
                before_test(function (target)
                    os.setenv("VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING", "1")
                end)
            end
            add_tests("contract", {runargs = {"[contract]~[death]~[capture],[vulkan]~[death]~[capture]"},
                                   realtime_output = true})
            -- The Vulkan [capture] case checks the scope markers enabled by DeviceDesc::enableCapture.
            add_tests("capture", {runargs = {"[capture]"}, realtime_output = true})
            add_tests("death", {runargs = {"[death]"}, realtime_output = true, run_timeout = 300000})
            add_tests("conformance", {runargs = {"[conformance]", "--order", "decl"}, realtime_output = true})
            -- Shared queues exercise the single-queue graphics path, which refuses presentation.
            add_tests("conformance-shared",
                      {runargs = {"-#", "[conformance]~[#PresentationConformanceTests]", "--order", "decl"},
                       runenvs = {ROJORHI_TEST_SHARED_QUEUES = "1"}, realtime_output = true})
            -- The imgui entry runs where a host ImGui target exists, as on the other backends.
            if imgui_target then
                add_tests("imgui", {runargs = {"[imgui]"}, realtime_output = true})
            end
        end
    else
        add_tests("contract", {runargs = {"[contract]~[death],[core]~[death],[null]~[death]"}, realtime_output = true})
        -- Each case spawns this executable again, so keep Catch2's summary in the log and bound a hang.
        add_tests("death", {runargs = {"[death]"}, realtime_output = true, run_timeout = 300000})
        if imgui_target then
            add_tests("imgui", {runargs = {"[imgui]"}, realtime_output = true})
        end
    end
    -- Conformance shaders compile for every target on any host; the rule needs only the Slang
    -- compiler, which setup fetches. Windows names it slangc.exe.
    add_rules("rojorhi.slang")
    set_values("slang.moduledir", path.join(component_dir, "Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(thirdparty_dir, is_host("windows") and "slang/bin/slangc.exe"
                                                         or "slang/bin/slangc"))
    add_files(path.join(component, "Shaders/Tests/*.slang"))
    -- SharedImport.slang reaches the test module through an include directory, which the non-recursive glob above
    -- keeps out of the entry files; EmbeddedShaders.h holds the configured backend's library of Standard.slang.
    set_values("slang.includedirs", path.join(component_dir, "Shaders/Tests/Modules"))
    set_values("slang.embed", "EmbeddedShaders.h")
    set_values("slang.embed_files", "Standard")
    -- AbiPrecise checks that its multiply and add stay two rounded operations; the other files keep the defaults.
    set_values("slang.precise_files", "AbiPrecise")
    -- Each file also compiles for the module's sets lowering, whose bindings the rule checks; nothing loads it.
    set_values("slang.sets", true)
    -- The probe is among those files, and the layout rule keeps it out of the conformance list: it
    -- compares the shared structs with what each target reflects.
    add_rules("rojorhi.shader_layout")
    set_values("slang.layout_probe", path.join(component_dir, "Shaders/Tests/LayoutProbe.slang"))
    set_values("slang.layout_map", "DrawRoot=rojoRHI::test::DrawRoot", "AtomicRoot=rojoRHI::test::AtomicRoot",
               "PreciseRoot=rojoRHI::test::PreciseRoot", "SharedAtomicRoot=rojoRHI::test::SharedAtomicRoot")
    set_values("slang.layout_include", "rojoRHI/RHI.h", "AbiExamples.h")
    if is_config("rojorhi_backend", "metal4") then
        add_tests("abi", {runargs = {"[abi]"}, runenvs = {MTL_DEBUG_LAYER = "1"}, realtime_output = true})
    else
        add_tests("abi", {runargs = {"[abi]"}, realtime_output = true})
    end
    -- A forced-validation build leaves the listed cases out of every entry, and a macOS host building for macosx
    -- leaves out the cases Tests/machine_exclusions.txt lists for its hw.model in every mode: each comma-separated
    -- clause of an entry's Catch2 filter takes a ~"name" for each of them, ahead of its own text, which also works
    -- before a plain case name. The lists are read on load, in script scope: the description scope cannot read a file.
    if has_config("rojorhi_force_validation") then
        set_values("rojorhi.validation_exclusions", path.join(component_dir, "Tests/forced_validation_exclusions.txt"))
    end
    if is_host("macosx") and is_plat("macosx") and os.isdir(path.join(component_dir, "Tests")) then
        set_values("rojorhi.machine_exclusions", path.join(component_dir, "Tests/machine_exclusions.txt"))
    end
    on_load(function (target)
        local validation_file = table.wrap(target:values("rojorhi.validation_exclusions"))[1]
        local machine_file = table.wrap(target:values("rojorhi.machine_exclusions"))[1]
        if not validation_file and not machine_file then
            return
        end
        local function read_exclusions(file, label, with_model, model)
            assert(os.isfile(file), format("%s reads %s, which does not exist", label, file))
            local names = {}
            for line in io.lines(file) do
                line = line:trim()
                if line ~= "" and not line:startswith("#") then
                    if with_model then
                        local name, entry_model, reason = line:match('^"([^"]+)"%s+(%S+)%s+(%S.*)$')
                        assert(name and entry_model and reason,
                               format("%s: expected a quoted case name, a hardware model and a reason, got: %s",
                                      file, line))
                        if not model or entry_model == model then
                            table.insert(names, name)
                        end
                    else
                        local name = line:match('^"([^"]+)"%s+%S')
                        assert(name, format("%s: expected a quoted case name and a reason, got: %s", file, line))
                        table.insert(names, name)
                    end
                end
            end
            return names
        end
        local seen = {}
        local excluded = ""
        local function add_excluded(names)
            for _, name in ipairs(names) do
                local key = name:lower()
                if not seen[key] then
                    seen[key] = true
                    -- A comma ends a filter and a bracket starts a tag, even between quotes, unless a backslash escapes it.
                    excluded = excluded .. '~"' .. name:gsub("[\\,%[%]]", "\\%0") .. '"'
                end
            end
        end
        local label = "rojorhi_force_validation=y"
        if validation_file then
            add_excluded(read_exclusions(validation_file, label, false))
        end
        if machine_file then
            local out = try {function () return os.iorunv("/usr/sbin/sysctl", {"-n", "hw.model"}) end}
            local model = out and out:trim() or ""
            if model == "" or model:find("%s") then
                model = nil
                cprint("${yellow}warning: machine exclusions could not read the host hardware model with /usr/sbin/sysctl -n hw.model; leaving out every listed case")
            end
            local machine_label = model and ("machine exclusions for " .. model) or "machine exclusions"
            label = validation_file and (label .. " and " .. machine_label) or machine_label
            add_excluded(read_exclusions(machine_file, machine_label, true, model))
        end
        if excluded == "" then
            return
        end
        for _, test in ipairs(table.wrap(target:get("tests"))) do
            -- An entry this cannot rewrite safely fails the configure.
            local function accept(ok, reason)
                assert(ok, format("%s cannot leave the listed cases out of test %s: %s",
                                  label, test, reason))
            end
            local args = {}
            local previous = nil
            local filtered = false
            for _, arg in ipairs(table.wrap(target:extraconf("tests", test).runargs)) do
                -- Every argument but -#, --order and the value of --order is a filter.
                if arg ~= "-#" and arg ~= "--order" and previous ~= "--order" then
                    accept(not arg:startswith("-"), "it has an option other than -# and --order <value>: " .. arg)
                    accept(not arg:find('["\\]'), "its filter holds a quote or a backslash: " .. arg)
                    local clauses = {}
                    for _, clause in ipairs(arg:split(",", {plain = true, strict = true})) do
                        accept(clause:trim() ~= "", "its filter has an empty clause: " .. arg)
                        table.insert(clauses, excluded .. clause)
                    end
                    table.insert(args, table.concat(clauses, ","))
                    filtered = true
                else
                    table.insert(args, arg)
                end
                previous = arg
            end
            accept(filtered, "it has no filter")
            target:extraconf_set("tests", test, "runargs", args)
        end
    end)
    -- Android and iOS binaries run under a device or simulator runner rather than xmake test, so the build writes
    -- every test registered above into entries.json beside the binary: its arguments, environment and time limit,
    -- whether the build enables the validation layer, for a vulkan build its rojorhi_vulkan_features value, and the
    -- SHA-256 of the binary it was written for. On iOS the build also stages Tests/Fixtures into Fixtures/ beside the
    -- binary. The hook runs after the link and any strip.
    if is_plat("iphoneos") then
        set_values("rojorhi.fixtures_dir", path.join(component_dir, "Tests/Fixtures"))
    end
    if is_plat("android", "iphoneos") then
        after_build(function (target)
            import("core.base.json")
            local fixtures = target:values("rojorhi.fixtures_dir")
            if type(fixtures) == "table" then
                fixtures = fixtures[1]
            end
            if fixtures then
                local destination = path.join(target:targetdir(), "Fixtures")
                assert(path.filename(destination) == "Fixtures", "refusing to remove non-Fixtures directory")
                os.rm(destination)
                os.mkdir(destination)
                for _, file in ipairs(os.files(path.join(fixtures, "**"))) do
                    local relative = path.relative(file, fixtures)
                    local dest = path.join(destination, relative)
                    os.mkdir(path.directory(dest))
                    os.cp(file, dest)
                end
            end
            local entries = {}
            for _, name in ipairs(table.wrap(target:get("tests"))) do
                local test = target:extraconf("tests", name)
                entries[name] = {args = json.mark_as_array(table.wrap(test.runargs)), env = test.runenvs or {},
                                 timeout_ms = test.run_timeout or json.null}
            end
            local manifest = {schema = 1, backend = get_config("rojorhi_backend"), mode = get_config("mode"),
                              arch = target:arch(), validation = target:values("rojorhi.validation") == true,
                              binary_sha256 = hash.sha256(target:targetfile()), entries = entries}
            if manifest.backend == "vulkan" then
                manifest.vulkan_features = get_config("rojorhi_vulkan_features") or "all"
            end
            json.savefile(path.join(target:targetdir(), "entries.json"), manifest)
        end)
    end

-- The development-only targets, the benchmark harness and the probes, live in dev.lua, which a public
-- export of the component omits; they take the helpers above through the rojorhi_dev table.
if os.isfile(path.join(os.scriptdir(), "dev.lua")) then
    rojorhi_dev = {component = component, component_dir = component_dir, thirdparty = thirdparty,
                   thirdparty_dir = thirdparty_dir, release_lto = release_lto, warn_unreachable = warn_unreachable,
                   d3d12_selection = d3d12_selection, unreachable_after_stubs = unreachable_after_stubs}
    includes("dev.lua")
end
