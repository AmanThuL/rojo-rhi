---
name: rojorhi-start
description: Use when starting a C++ project on RojoRHI from setup through a first dispatch.
metadata:
  version: "1.3.3"
---

# Start a RojoRHI Project

## When to use

Use this skill when starting a C++23 project on RojoRHI, fetching vendored dependencies, configuring
a backend (`metal4`, `d3d12`, `vulkan` or `null`), verifying tests, or writing a first headless
compute dispatch.

There are no binding slots, descriptor sets or vertex layouts; a shader imports the RojoRHI Slang
module and declares no bindings.

## Steps

1. Verify prerequisites: xmake 3.0.5 or newer, Git, and Python 3 (`python3` or `python`) on `PATH`.
   On Apple silicon macOS 26 or later, install Xcode 26 or later and check `xcrun metal --version`
   (or run `xcodebuild -downloadComponent MetalToolchain`). On Windows 11 x64, use a Visual Studio
   developer command prompt with MSVC C++23 and install Graphics Tools from an elevated prompt via
   `dism /online /add-capability /capabilityname:Tools.Graphics.DirectX~~~~0.0.1.0` to avoid
   `DXGI_ERROR_SDK_COMPONENT_MISSING` in Debug builds. A Debug build of the `vulkan` backend loads
   the Khronos validation layer from the Vulkan SDK; without the SDK, configure with
   `--rojorhi_vulkan_debug=off`.
2. Mount RojoRHI as a Git submodule at `RojoRHI/` pinned to the release tag this skill came
   with, and read `llms.txt` and `docs/agents/` from that checkout. Then fetch vendored
   dependencies into `RojoRHI/ThirdParty/` from inside the submodule with `-P .`:

```
cd RojoRHI
xmake setup -P .
cd ..
```

   In a standalone clone, run `xmake setup` from the repository root. Keep the default
   directory: setup always fills `RojoRHI/ThirdParty/`, and the lines below name it.
3. Include `RojoRHI/xmake/targets.lua` in your `xmake.lua` and link `RojoRHI`. The `rojorhi.slang`
   rule compiles each `.slang` file of the target against the RojoRHI module and, with
   `slang.embed`, writes a header of that name holding each library as
   `embedded::k<File>Library`. On `d3d12`, add `rojorhi.d3d12_runtime` and set
   `rojorhi.thirdparty` to copy the Agility SDK runtime beside the binary (for CMake consumers,
   see `docs/guides/cmake-consumer.md`):

```lua
set_languages("c++23")
add_rules("mode.debug", "mode.release")
includes("RojoRHI/xmake/targets.lua")

local rojorhi = path.join(os.scriptdir(), "RojoRHI")
local slangc = is_host("windows") and "slangc.exe" or "slangc"

target("MyRenderer")
    set_kind("binary")
    add_files("Source/*.cpp")
    add_deps("RojoRHI")
    add_rules("rojorhi.slang")
    add_files("Source/*.slang")
    set_values("slang.moduledir", path.join(rojorhi, "Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(rojorhi, "ThirdParty/slang/bin", slangc))
    set_values("slang.embed", "Shaders.h")
    if is_config("rojorhi_backend", "d3d12") then
        add_rules("rojorhi.d3d12_runtime")
        set_values("rojorhi.thirdparty", path.join(rojorhi, "ThirdParty"))
    end
```

4. Configure a Debug build at your project root naming `--rojorhi_backend` (`metal4`, or on
   Windows `d3d12` or `vulkan`, or `null`), build, and run:

```
xmake f -m debug -y --rojorhi_backend=metal4
xmake
xmake run MyRenderer
```

   To run RojoRHI tests from `RojoRHI/`, configure with `-P .` and run
   `xmake test RojoRHITests/contract -P .` (plus `xmake test RojoRHITests/conformance -P .` on a
   GPU backend with its hardware; a `null` build has no conformance entry). To build
   `RojoRHITests` from your own project, add `add_requires("catch2 3.x")` to your `xmake.lua` and
   run `xmake build RojoRHITests`.
5. Model your first dispatch on `Examples/01_HelloCompute/main.cpp` and
   `Examples/01_HelloCompute/HelloCompute.slang`, with your own check of each `Result` in place
   of the example's `Common/Example.h`. Include `<rojoRHI/RHI.h>` and `"Shaders.h"`, call
   `createDevice` with `DeviceDesc::validation` in Debug builds, load a `ShaderLibrary` with
   `device.loadShaderLibrary`, create a `Pipeline` with `ComputePipelineDesc`, create input,
   `BufferUsage::ShaderWrite`, and `Memory::Readback` buffers, and create a `Fence`.
6. Record work inside `device.beginFrame()` and `device.endFrame()`. Acquire a `CommandList` on
   `QueueType::Compute`, call `list.setPipeline`, pass `device.address(...)` values in a root
   struct via `list.pushRoot`, call `list.dispatch`, insert a `BufferBarrier`
   (`Stage::ComputeShader` and `Access::ShaderWrite` to `Stage::Copy` and `Access::CopyRead`), call
   `list.copyBuffer`, and call `list.end()`. Submit on `QueueType::Compute` signaling a
   `FenceValue`, submit a wait on that `FenceValue` to `QueueType::Graphics`, call
   `device.endFrame()`, wait via `device.wait`, read via `device.cpuPointer`, and destroy resources
   before `destroyDevice`. In Slang, write `import RojoRHI;`, read the root block with
   `rojoRHI::root<T>()`, and access buffers through `rojoRHI::load<T>` and `rojoRHI::store<T>`.

## Rules that are easy to break

- Include `RojoRHI/xmake/targets.lua`, never RojoRHI's root `xmake.lua`.
- Pass `-P .` for `xmake` commands targeting the `RojoRHI/` submodule, or xmake uses your root.
- Name `--rojorhi_backend` on every `xmake f`: the default is `metal4` on macOS and `null`
  elsewhere.
- Run headless compute inside `beginFrame()` / `endFrame()`, and wait on its fence on
  `QueueType::Graphics` before `endFrame()` so the frame joins the compute work.
- Place a `BufferBarrier` between `list.dispatch` and `list.copyBuffer`; list commands are not
  implicitly ordered. Wait on a `FenceValue` via `device.wait` before reading `Memory::Readback`.
- Below a backend's device floor (`docs/spec/02-device.md`), `createDevice` fails with no reduced
  mode. On Windows, WARP is not hardware conformance; `d3d12` and `vulkan` each pass T1 on one GPU
  (NVIDIA GeForce RTX 3080 Ti, driver 621.14), other vendors' GPUs not tested, with overhead
  budgets not yet met.

## Where to read

- `docs/guides/getting-started.md`, `docs/guides/cmake-consumer.md`, and `llms.txt`
- `docs/spec/00-conventions.md`, `docs/spec/01-fundamentals.md`, `docs/spec/02-device.md`,
  `docs/spec/05-shader-abi.md`, and `docs/spec/A-cost-summary.md`
- `Examples/README.md`, `Examples/01_HelloCompute/main.cpp`,
  `Examples/01_HelloCompute/HelloCompute.slang`, `Examples/02_Triangle/main.cpp`, and
  `Examples/02_Triangle/Triangle.slang`
