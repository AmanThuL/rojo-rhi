# RojoRHI

RojoRHI is an address-first rendering hardware interface in dependency-free C++23, with
native Metal 4, Direct3D 12 and Vulkan behind one Slang shader ABI.

[![Build and GPU-free checks](https://img.shields.io/github/actions/workflow/status/AmanThuL/rojo-rhi/ci.yml?label=build%20and%20GPU-free%20checks)](https://github.com/AmanThuL/rojo-rhi/actions/workflows/ci.yml)
![Latest release](https://img.shields.io/github/v/release/AmanThuL/rojo-rhi) ![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue)
![C++23](https://img.shields.io/badge/C%2B%2B-23-blue)
![Metal 4: conformance passing on 1 GPU](https://img.shields.io/badge/Metal%204-conformance%20passing%20(1%20GPU)-brightgreen)
![Direct3D 12: conformance passing on 1 GPU](https://img.shields.io/badge/Direct3D%2012-conformance%20passing%20(1%20GPU)-brightgreen)
![Vulkan: conformance passing on 1 GPU](https://img.shields.io/badge/Vulkan-conformance%20passing%20(1%20GPU)-brightgreen)

![04_GpuDrivenCulling on Metal 4: a compute pass culls 16,384 cubes into counted indirect draws](docs/images/examples/04_GpuDrivenCulling-metal4.webp)

## What it is, and who it is for

RojoRHI is for teams writing a new GPU-driven renderer with their own Slang shaders. Every draw or
dispatch passes one root block containing GPU addresses and heap indices, with no binding slots,
descriptor sets or pipeline layouts; one Slang module, `RojoRHI`, lowers that model per backend.

As of October 2026, none of the open-source rendering hardware interfaces the project compared
combined Direct3D 12, Metal 4 and a pointer-first root model.
[NoGraphicsAPI](https://github.com/sebbbi/NoGraphicsAPI),
by the author of the "No Graphics API" proposal that RojoRHI's shader-facing model follows, has a
native Metal 4 backend among others and no Direct3D 12 backend.

## A first dispatch

This excerpt from `01_HelloCompute` passes buffer addresses in a root block and dispatches with no
binding declared anywhere.

```cpp
struct SaxpyRoot
{
    Addr x;
    Addr y;
    Addr result;
    float a;
    uint32_t count;
};
// ...
device.beginFrame();
CommandList list = device.acquireCommandList(QueueType::Compute, "saxpy");
list.setPipeline(saxpy);
list.pushRoot(SaxpyRoot{ .x = device.address(xs), .y = device.address(ys), .result = device.address(result), .a = kA, .count = kCount });
list.dispatch((kCount + 63) / 64, 1, 1);
```

```slang
import RojoRHI;
// ... SaxpyRoot, declared with rojoRHI::Addr fields
[shader("compute")]
[numthreads(64, 1, 1)]
void saxpy(uint3 thread : SV_DispatchThreadID)
{
    // Reads the block bound by pushRoot. The module owns that binding, so this shader declares none.
    SaxpyRoot root = rojoRHI::root<SaxpyRoot>();
    if (thread.x >= root.count)
    {
        return;
    }
    float x = rojoRHI::load<float>(root.x, thread.x);
    float y = rojoRHI::load<float>(root.y, thread.x);
    rojoRHI::store<float>(root.result, thread.x, root.a * x + y);
}
```

[`Examples/`](Examples/README.md) holds the complete `01_HelloCompute` program and eleven more:
a triangle with no vertex layout, 256 textures picked by heap index, indirect culling via `drawId`,
task and mesh shaders, async compute with timeline fences, temporal upscaling, two render targets
aliased in one heap, a scene of 65,025 objects culled into one counted indirect draw, that scene
culled against a depth pyramid in two phases, a sparse texture streamed by feedback, and the culled
scene composed across the graphics and compute queues.

## Shader ABI and validation

- **Root block and `Addr`.** `CommandList::pushRoot(value)` allocates, copies and binds per-draw
  data from frame upload memory in one call; `CommandList::setRoot(Addr)` binds an existing root
  without re-uploading. `Addr` is an 8-byte buffer address: a GPU virtual address on Metal 4, a
  buffer device address on Vulkan, and a raw-buffer heap index plus byte offset on Direct3D 12
  (HLSL and DXIL have no pointers). Shared C++/Slang structs carry `Addr`, never raw 64-bit
  pointers, and shaders access it via `rojoRHI::load<T>` and `rojoRHI::store<T>`.
- **Heaps, built-ins and pipelines.** `ViewIndex` and `SamplerIndex` are 32-bit indices into two
  global heaps for textures and samplers. `vertexIndex()`, `instanceIndex()` and `drawId()` mean
  the same on every backend. Shaders pull their own vertices, pipelines hold only state baked at
  creation, and shaders are compiled offline, never at run time.
- **Published cost.** Dereferencing an `Addr` is native on Metal 4 and Vulkan and costs one
  descriptor fetch per distinct base on Direct3D 12, so root fields and heap indices are recommended
  for hot per-draw data ([shader ABI, part 2](docs/spec/05-shader-abi-part2.md)). [The cost
  summary](docs/spec/A-cost-summary.md) lists each entry's cost class per backend.
- **Reflection and ABI versioning.** One Slang source compiles to a Metal library, DXIL and
  SPIR-V. Shared structs are checked at build time against Slang reflection, failing the build on
  layout drift. Each compiled library records `ROJORHI_SHADER_ABI_VERSION` (now 4), and
  `Device::loadShaderLibrary` refuses another version with `ShaderAbiMismatch`.
- **Debug validation and Null backend.** Misuse is fatal in Debug builds, where every valid-usage
  rule has a check and death test; Release builds omit the checks and pay nothing. Selected via
  `DeviceDesc::validation` in Debug, a backend-neutral tracker checks barriers, observable
  accesses, cross-queue ordering and lifetimes, checking necessity as well as sufficiency so a
  missing barrier is reported even on a GPU that runs without it
  ([diagnostics](docs/spec/14-diagnostics.md)). A test-only Null backend implements the whole
  interface with the tracker and runs on any host with no GPU.

## Platforms

| Backend | OS | Minimum hardware | Tested on | Conformance | CPU cost against native |
|---|---|---|---|---|---|
| Metal 4 | macOS 26 or later | Apple silicon, GPU family Apple7 or newer | Apple M4 Pro, macOS 27.2.1 | passes, under Metal's validation layer | [full results](docs/performance.md) |
| Direct3D 12 | Windows 11 x64 | Feature level 12_2 (NVIDIA RTX 20 series, AMD RDNA 2, Intel Arc or newer) | NVIDIA GeForce RTX 3080 Ti, driver 621.14; other vendors' GPUs not tested | passes on that one GPU, under GPU-based validation | above the project's budgets when last measured; [full results](docs/performance.md) |
| Vulkan | Windows 11 x64 | Vulkan 1.4 and a driver that reports `VK_EXT_descriptor_heap`, `VK_KHR_shader_untyped_pointers`, `VK_KHR_device_address_commands`, `VK_EXT_mesh_shader`, `VK_KHR_acceleration_structure`, `VK_KHR_ray_query` and `VK_KHR_calibrated_timestamps` (or its EXT spelling); the hardware class is Direct3D 12's, and a GPU of it qualifies only on such a driver | NVIDIA GeForce RTX 3080 Ti, driver 621.14, presenting to Win32 windows; other vendors' GPUs and Linux not tested | passes on that one GPU, under the Khronos validation layer | [full results](docs/performance.md) |

Minimum hardware is checked when a device is created, failing creation below it with no reduced
mode; see [the device specification](docs/spec/02-device.md). Public headers live under
`Include/rojoRHI/`, are included as `<rojoRHI/RHI.h>`, and name no platform, windowing or
third-party type. An optional ImGui adapter builds as a separate target.

## Performance against native code

Each workload runs through RojoRHI and directly against the backend's native interface, doing the
same GPU work. Both are timed in Release with validation off on the backend's tested machine, with
budgets and statistics fixed first. [`docs/performance.md`](docs/performance.md) summarizes the
latest measurements for each backend that has them, every missed budget included.

Other properties keep the cost visible: a single backend is built per configuration, chosen when
xmake configures, with no virtual calls, and link-time optimization inlines small calls such as
`Device::capabilities`. RojoRHI creates no threads, and command recording takes no locks in Release
with native validation off, except when a command list claims a new frame-arena page and across a
DLSS upscale.

## What it is not

- **Not a backend for an existing engine.** It has no binding slots and no vertex-input state, so
  shaders written against slots or vertex layouts do not port onto it; every shader imports the
  `RojoRHI` module and pulls its own vertices.
- **Not a mobile or web interface.** The backends are Metal 4 on Apple silicon Macs, and
  Direct3D 12 and Vulkan on Windows 11.
- **Not a wide-compatibility layer.** On the platforms above, each backend has one hardware
  floor, checked when a device is created; below it creation fails, and there is no reduced mode.

## Building

RojoRHI builds with [xmake](https://xmake.io) 3.0.5 or later. On macOS, with the Metal toolchain
installed (`xcrun metal --version`):

```
xmake setup                  # fetches metal-cpp and Slang
xmake f -m debug -y          # the default backend on macOS
xmake                        # builds RojoRHI and the ImGui adapter
```

Run `xmake test RojoRHITests/contract` to execute the contract suite. [The getting-started
guide](docs/guides/getting-started.md) covers a clean clone through a running example and a project
of your own.

- **Starting a project.** [`Templates/Starter/`](Templates/Starter/README.md) is a small project to
  copy out of this repository: one compute dispatch without a window, with build files for xmake and
  for CMake.
- **Windows (Visual Studio developer command prompt).** `xmake setup` fetches Slang, the Agility
  SDK, DXC, FidelityFX and the Vulkan headers. Configure with `--rojorhi_backend=d3d12` or
  `--rojorhi_backend=vulkan`, then run `xmake` and `xmake test RojoRHITests/contract`. The Vulkan
  Debug build loads the Khronos validation layer from the Vulkan SDK; without it, pass
  `--rojorhi_vulkan_debug=off`.
- **No GPU (Null backend).** On any host, configure `--rojorhi_backend=null` and run
  `xmake test RojoRHITests/contract`.
- **Examples.** Examples run on Metal 4, on Direct3D 12 and on Vulkan on Windows, and fetch GLFW,
  so they are opt-in: `xmake f --rojorhi_examples=y`, then `xmake run 01_HelloCompute` (see
  [`Examples/README.md`](Examples/README.md)).
- **CMake consumers.** A consumer's CMake project can add RojoRHI from a release tree with
  `add_subdirectory` or FetchContent. CMake builds the library, and the ImGui adapter where the
  project names its ImGui target, for the Null, Metal 4, Direct3D 12 and Vulkan backends; [the CMake guide](docs/guides/cmake-consumer.md) gives both forms
  and the options.

## API features

What each backend offers, and which features a device reports for itself. Each backend's
verification status is under [Platforms](#platforms).

| Feature | Metal 4 | D3D12 | Notes |
|---|---|---|---|
| Mesh and task shaders | yes | yes | Reported by `Capabilities::meshTasks`. |
| Indirect mesh draws | device: Apple9 or newer | yes | Optional, reported by `Capabilities::meshTasksIndirect`. |
| Indirect draws with a GPU count | yes, encoded by a backend kernel | yes | Reported by `Capabilities::indirectDrawCount`. |
| Writes from vertex shaders | yes | yes | Reported by `Capabilities::vertexStageWrites`. |
| 16-bit floats in shaders (`half`) | yes | device: native 16-bit shader operations | Optional, reported by `Capabilities::float16`; a `half` may not cross stages on Vulkan. |
| Wave operations in compute shaders | yes | yes | Optional, reported by `Capabilities::waveOps`; on Vulkan, device: subgroup ballot and arithmetic operations. |
| Draws per indirect call | 65,536 | 16,777,216 | A limit, `Limits::maxDrawIndirectCount`: the device's value, at least 65,535 on Metal 4 and D3D12. |
| Sparse tiles | device: every Apple7 Mac, Apple8 or newer | device: tiled resources tier 2 or higher; 3D textures need tier 3; no 1D | Optional, reported by `Capabilities::placementSparse`; 64 KiB tiles. |
| Upscalers | MetalFX | FSR, when its runtime sits beside the executable | Optional: `Capabilities::upscalers` lists the kinds a device offers, and an unlisted kind fails creation rather than being replaced. |
| Wireframe fill | yes | yes | Reported by `Capabilities::wireframe`. |
| Scope timings | yes | yes | Opt-in with `DeviceDesc::scopeTimings`: scopes, render passes and upscales are timed on the GPU, on the queues that can write timestamps and up to the backend's capacity; Metal 4 times a render pass but not a scope inside it. Reported by `Capabilities::scopeTimings`. |
| Conservative rasterization | no | device: tier 1 or higher (tier 3 on the tested GPU) | Optional, reported by `Capabilities::conservativeRaster`; triangles only. |
| GPU capture | with `MTL_CAPTURE_ENABLED=1` | with `DeviceDesc::enableCapture` and PIX installed | Reported by `Capabilities::capture`; `beginCapture` returns `Unsupported` otherwise. |

**yes**: on every device at the minimum hardware. **no**: on no device. **device**: reported by
each device, true where the condition holds. A number is the value the backend reports. A feature
the interface does not name is not offered on any backend.

The Vulkan backend's devices report upscalers, placement sparse resources, conservative
rasterization and GPU capture absent.

## Documentation

- [The API reference](docs/spec/00-conventions.md) specifies every entry, starting with
  conventions; [the shader ABI](docs/spec/05-shader-abi.md) and [the cost
  summary](docs/spec/A-cost-summary.md) are the chapters to read first.
- [`Examples/`](Examples/README.md) holds small programs and a gallery of their frames.
- `Skills/` holds three skills for a coding agent that uses the library: [starting a
  project](Skills/rojorhi-start/SKILL.md), [writing a GPU-driven
  draw](Skills/rojorhi-gpu-driven-draw/SKILL.md) and [debugging a failed valid-usage
  rule](Skills/rojorhi-debug-a-rule/SKILL.md).
- [`CHANGELOG.md`](CHANGELOG.md) records changes per release, with breaking changes marked.
- [`CONTRIBUTING.md`](CONTRIBUTING.md) covers bug reports, hardware reports and small fixes, and
  [`SECURITY.md`](SECURITY.md) covers private vulnerability reports.

## Versioning

This repository carries releases only: one commit per version, tagged `vX.Y.Z`; pin a tag, not a
branch. There is no binary compatibility; build from source. Code that uses the interface as the
reference describes it keeps compiling until a new first number. Fill descriptors by member name,
give a `switch` over a RojoRHI enumeration a `default`, and avoid `using namespace rojoRHI`, because
any release may add a field, an enumerator or a name. RojoRHI does not follow Semantic Versioning in
the third number: from 1.4.1 a release that raises only that number may add to the interface, and
its changelog entry opens by saying what it adds and whether shader libraries must be rebuilt.

## Licence

Licensed under the Apache License, Version 2.0; see [`LICENSE`](LICENSE).
