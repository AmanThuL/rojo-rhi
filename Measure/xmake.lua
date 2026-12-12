-- Standalone paired measurements under Measure/. They build on the metal4 and d3d12 backends
-- with `xmake f --rojorhi_measure=y`, and with the examples, so that CI's examples job builds them.
option("rojorhi_measure")
    set_default(false)
    set_showmenu(true)
    set_description("Build the standalone measurements under Measure/ (metal4 or d3d12)")
option_end()

if not (has_config("rojorhi_measure") or has_config("rojorhi_examples")) or not (is_config("rojorhi_backend", "metal4") or is_config("rojorhi_backend", "d3d12")) then
    return
end

local measure_dir = os.scriptdir()
local component_dir = path.directory(measure_dir)
local thirdparty_dir = path.join(component_dir, "ThirdParty")

target("RojoRHIMeasureIndexedDraw")
    set_kind("binary")
    set_targetdir("$(builddir)/$(plat)/$(arch)/$(mode)/measure/indexed-draw")
    add_files("IndexedDraw/main.cpp", "IndexedDraw/RojoRHI.cpp")
    add_includedirs("IndexedDraw")
    add_deps("RojoRHI")
    add_rules("rojorhi.slang")
    add_files("IndexedDraw/IndexedDraw.slang")
    set_values("slang.moduledir", path.join(component_dir, "Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(thirdparty_dir, is_host("windows") and "slang/bin/slangc.exe" or "slang/bin/slangc"))
    set_values("slang.embed", "Shaders.h")
    if is_mode("release") then
        set_policy("build.optimization.lto", true)
    end
    if is_config("rojorhi_backend", "metal4") then
        add_files("IndexedDraw/NativeMetal4.cpp")
        add_deps("RojoRHIMetalCpp")
        add_sysincludedirs(path.relative(path.join(thirdparty_dir, "metal-cpp"), measure_dir))
        add_frameworks("Metal", "QuartzCore", "Foundation")
        add_defines("ROJORHI_MEASURE_BACKEND_METAL4")
    elseif is_config("rojorhi_backend", "d3d12") then
        add_files("IndexedDraw/NativeD3D12.cpp")
        add_sysincludedirs(path.join(thirdparty_dir, "agility/include"))
        add_syslinks("d3d12", "dxgi", "dxguid")
        add_rules("rojorhi.d3d12_runtime")
        set_values("rojorhi.thirdparty", thirdparty_dir)
        add_defines("ROJORHI_MEASURE_BACKEND_D3D12", "WIN32_LEAN_AND_MEAN", "NOMINMAX")
        add_options("rojorhi_d3d12_adapter", "rojorhi_d3d12_debug")
        if is_config("rojorhi_d3d12_adapter", "warp") then
            add_defines("ROJORHI_D3D12_ADAPTER_WARP")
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
        if is_mode("release") then
            add_cxflags("/wd4702", "/wd4722")
        end
    end
target_end()
