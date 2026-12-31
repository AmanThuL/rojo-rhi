# Getting Started

This guide takes a clean clone of RojoRHI to a passing test suite, a running example and a first
program of your own that links the library. It assumes C++ and a terminal, and nothing about
RojoRHI. The [README](../../README.md) gives the platform table and the short form of these
commands; this page is the full path, one platform at a time.

RojoRHI builds one backend per build, chosen when xmake configures from the list below. In it, T1
names the project's conformance cases, which run on a GPU and check its results on the CPU.

- `metal4`, the Metal 4 backend, on macOS, where it is the default.
- `d3d12`, the Direct3D 12 backend, on Windows, is implemented and conformant (T1) on one GPU, an
  NVIDIA GeForce RTX 3080 Ti on driver 621.14, with its overhead budgets not yet met and other
  vendors unverified.
- `vulkan`, the Vulkan backend, on Windows 11 x64, presenting to Win32 windows, is implemented and
  conformant (T1) on the same GPU, with its overhead budgets not yet met and other vendors, Linux
  and the other window systems unverified. A Vulkan configure on x86-64 Linux builds, but creating
  a device there fails with `Unsupported`, because the floor is Windows 11 x64.
- `null`, a test-only backend that implements the whole interface on any host with no GPU.

## 1. Prerequisites

On every host: [xmake](https://xmake.io), Git, and Python 3 on `PATH` as `python3` or `python`.
`xmake setup` fetches through Git, and the shader rule packages compiled shaders with Python.

**macOS** on Apple silicon, macOS 26 or later:

- Xcode 26 or later, with the Metal toolchain: `xcrun metal --version` prints a version once it is
  installed, and `xcodebuild -downloadComponent MetalToolchain` installs it when it is not.

**Windows 11** x64:

- Visual Studio with MSVC and its C++23 support; run every command below from a Visual Studio
  developer command prompt.
- The Windows optional feature Graphics Tools, which a Debug build needs, because it turns on the
  native debug layer; without it device creation fails with `DXGI_ERROR_SDK_COMPONENT_MISSING`.
  From an elevated prompt:
  `dism /online /add-capability /capabilityname:Tools.Graphics.DirectX~~~~0.0.1.0`.
- For the Vulkan backend, a Vulkan loader, `vulkan-1.dll`, in the Windows system directory. RojoRHI
  neither fetches nor ships one; without it, `createDevice` fails with `Unsupported`.
- Also for Vulkan, the [Vulkan SDK](https://vulkan.lunarg.com/sdk/home), which registers the
  Khronos validation layer that a Debug build loads. Without the layer, `createDevice` fails with
  `Unsupported` and a message that names both fixes: install the SDK, or configure with
  `--rojorhi_vulkan_debug=off`, which builds Debug without the layer.

The build requires xmake 3.0.5 or newer and refuses older versions. This guide was checked with
xmake v3.1.2 on macOS and Windows; CI builds with the latest xmake release.

The device floor of each backend, checked when a device is created, is in
[the device chapter](../spec/02-device.md); below it creation fails, with no reduced mode.

## 2. Set up and configure

From the root of the clone, fetch the vendored dependencies once, into `ThirdParty/`, then configure
a Debug build for one backend: `metal4` on macOS, `d3d12` or `vulkan` on Windows, or `null` on any
of the platforms. On macOS, for example:

```
xmake setup
xmake f -m debug -y --rojorhi_backend=metal4
```

`xmake setup` fetches metal-cpp and Slang on macOS; Slang, the Agility SDK, WARP, DXC, FidelityFX
and the Vulkan headers on Windows; and Slang and the Vulkan headers on x86-64 Linux. On every host
it also fetches Dear ImGui, which the ImGui adapter builds against. xmake keeps an option a later
`xmake f` leaves out, so name the backend in every configure.

An Android build is a cross-build, checked from macOS and Windows hosts. A `vulkan` device opens on
the emulator and has opened on one phone chip, where the tests ran without the
validation layer: Android is not a supported platform. `--android` adds the NDK, that layer and the
Vulkan headers to what setup fetches. `-a` is `arm64-v8a` or `x86_64`; `$PWD` is `%CD%` in `cmd`:

```
xmake setup --android
xmake f -p android -a arm64-v8a --ndk="$PWD/ThirdParty/android-ndk" --ndk_sdkver=34 -m debug --rojorhi_backend=vulkan -y
xmake build RojoRHITests
```

## 3. Build and test

`xmake` builds the library and the ImGui adapter, and `xmake build RojoRHITests` the test program.
Then run the contract cases, which check the interface's behaviour on your backend, and, on macOS
and Windows, the conformance cases, which render, dispatch and read results back:

```
xmake
xmake build RojoRHITests
xmake test RojoRHITests/contract
xmake test RojoRHITests/conformance
```

The Null backend has no conformance entry. Each build has more entries, among them `death`, which
checks that misuse stops the program, and `abi`, which checks the shader ABI's shared layouts. On
macOS every entry runs under Metal's validation layer, `MTL_DEBUG_LAYER=1`, which the entry sets
itself, and the Metal 4 entries need the Mac's GPU. On Windows the entries run on the GPU by
default; what counts is conformance on hardware, not a D3D12 run on WARP, the software adapter.

The Metal 4 backend is tested under that layer, not under Metal's shader validation,
`MTL_SHADER_VALIDATION=1`, where two things are known to go wrong. A program-scope constant array,
such as `static const float2 kCorners[6]`, indexed by a value known only at run time, reads as zero
in the vertex, fragment, task and mesh stages; compute shaders read it correctly. And the draws of
`drawIndirect`, `drawIndexedIndirect` and `drawMeshTasksIndirect` with `maxCount` above 1, which a
kernel encodes into an indirect command buffer, can be dropped with no error; counted draws encoded
inside a pass are unverified under it. For the array, either declare it inside the function that
reads it, without `static`, or set `MTL_SHADER_VALIDATION_DISABLE_PIPELINES` to the exact labels of
those pipelines, separated by commas with no spaces, which turns shader validation off for them.

Checks come in tiers. A Debug build checks arguments, handle generations and scope rules, and a
broken one stops the program with its valid-usage identifier, as `VU-rojo-cmd-0001`. A device
created with `DeviceDesc::validation` in a Debug build also runs the validation tracker, which
checks barriers, cross-queue ordering and lifetimes. Release builds leave every check out
([fundamentals](../spec/01-fundamentals.md)).

On Windows, the default MSVC Debug CRT can answer that `std::abort` with a modal dialog and hang an
unattended program; RojoRHI's test runner already handles this. With these first in `main`, from
`<stdlib.h>`, and the default `SIGABRT` handler, your program ends at once with exit code 3:

```cpp
_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // abort(): no dialog
_set_error_mode(_OUT_TO_STDERR);                              // assert(): standard error
```

## 4. Run an example

The examples build on the Metal 4, D3D12 and Vulkan backends, the last on Windows, and are opt-in,
since the first build fetches GLFW for their window through xmake's package manager. On macOS:

```
xmake f -m debug -y --rojorhi_backend=metal4 --rojorhi_examples=y
xmake
xmake run 02_Triangle
```

On Windows, set `--rojorhi_backend` to `d3d12` or `vulkan`; the other two commands are the same.

A window opens with one rotating triangle; closing it ends the program. On macOS the build may
print a Slang warning, `writable resources in non-void vertex function`, for `Triangle.slang`, and
a line saying DXIL was skipped because the probe could not load `dxc`; neither stops the build.

[`Examples/02_Triangle`](../../Examples/02_Triangle/main.cpp) is the shortest program that
presents, and it shows the model the rest of the interface follows:

- **No vertex layout.** The pipeline names a vertex and a fragment entry point of a Slang library
  and one color format, and nothing about vertices.
- **The shader pulls its vertices.** Each frame, `CommandList::uploadFrameData` copies the three
  vertices into the frame's upload memory and returns their `Addr`, and `CommandList::pushRoot`
  binds a small root block holding that address. In
  [`Triangle.slang`](../../Examples/02_Triangle/Triangle.slang),
  `rojoRHI::root<TriangleRoot>()` reads the block and `rojoRHI::load<Vertex>` reads the vertex at
  `rojoRHI::vertexIndex(ids)`. Neither the C++ nor the shader declares a binding.
- **A frame is explicit.** `Device::beginFrame` waits for the frame slot to come free, and
  `Swapchain::acquire` returns the image; when it returns a null texture, the program closes the
  frame with `Device::endFrame` and skips it. Otherwise one command list moves the image to its
  attachment layout, clears it, draws and moves it to `Layout::Present`, and `CommandList::end`,
  `Queue::submit`, `Queue::present` and `Device::endFrame` close the frame.
- **Barriers are the caller's.** The program writes both layout barriers. The example's Debug builds
  set `DeviceDesc::validation`, so a missing one stops the program with the rule it breaks.

[`Examples/README.md`](../../Examples/README.md) lists the other examples.

## 5. Use RojoRHI in your own xmake project

Mount the repository as a submodule at `RojoRHI/`, check out a release tag, here v1.5.2, and commit
the pin in your project:

```
git submodule add https://github.com/AmanThuL/rojo-rhi.git RojoRHI
git -C RojoRHI checkout v1.5.2
git add .gitmodules RojoRHI
git commit -m "Add RojoRHI v1.5.2"
```

Then fetch RojoRHI's dependencies. `xmake setup` writes them into `ThirdParty/` of the checkout it
runs in, so choose the checkout first:

- **The submodule**, for the fewest steps. `targets.lua` looks in `RojoRHI/ThirdParty/` by default,
  and Git ignores that directory.
- **A separate clone** at the same tag, when nothing may be written into the submodule or several
  projects share one copy. Run `xmake setup` in it as in section 2. In your `xmake.lua` below, the
  `rojorhi_thirdparty` line becomes `rojorhi_thirdparty = "<clone>/ThirdParty"`, with the clone's
  absolute path in forward slashes, on Windows too. Run RojoRHI's own tests in that clone.

For the submodule, run the commands below. **The `-P .` rule:** xmake takes as the project root the
outermost directory above the current one that holds an `xmake.lua`: in your checkout, yours, not
`RojoRHI/`. A command meant for RojoRHI alone needs `-P .`, or it acts on your project:

```
cd RojoRHI
xmake setup -P .
cd ..
```

Your project's `xmake.lua` includes RojoRHI's target file, `RojoRHI/xmake/targets.lua`, and links
the `RojoRHI` target. It never includes RojoRHI's own root `xmake.lua`, whose settings are for a
standalone build. A D3D12 build also needs the Agility SDK's runtime beside the executable, which a
`targets.lua` rule copies there from the directory setup filled (the `if` block below).
`targets.lua` reads the global `rojorhi_thirdparty`: set it before `includes`, never as `local`:

```lua
set_languages("c++23")
add_rules("mode.debug", "mode.release")
rojorhi_thirdparty = path.join(os.scriptdir(), "RojoRHI/ThirdParty")
includes("RojoRHI/xmake/targets.lua")

target("MyRenderer")
    set_kind("binary")
    add_files("Source/*.cpp")
    add_deps("RojoRHI")
    if is_config("rojorhi_backend", "d3d12") then
        add_rules("rojorhi.d3d12_runtime")
        set_values("rojorhi.thirdparty", rojorhi_thirdparty)
    end
```

A target that has shaders adds the `rojorhi.slang` rule, which compiles each `.slang` file against
the RojoRHI module and writes a header holding each library as `embedded::k<File>Library`:

```lua
    add_rules("rojorhi.slang")
    add_files("Source/*.slang")
    set_values("slang.moduledir", path.join(os.scriptdir(), "RojoRHI/Shaders/RojoRHI"))
    set_values("slang.slangc", path.join(rojorhi_thirdparty, "slang/bin/slangc"))
    set_values("slang.embed", "Shaders.h")
```

On Windows the compiler is `slangc.exe`. Your code includes the one public header as
`<rojoRHI/RHI.h>`. A first `Source/main.cpp` opens a device, destroys it and exits:

```cpp
#include <rojoRHI/RHI.h>

int main()
{
    const rojoRHI::Result<rojoRHI::Device> device = rojoRHI::createDevice({});
    if (!device)
    {
        return 1;
    }
    rojoRHI::destroyDevice(*device);
    return 0;
}
```

At your project's root, configure with RojoRHI's options, which join your project's configure,
then build and run. Name the backend: away from macOS the default is `null`. On macOS:

```
xmake f -m debug -y --rojorhi_backend=metal4
xmake
xmake run MyRenderer
```

On Windows, configure with the backend option of section 2 instead. A plain `xmake` builds
`MyRenderer` and not RojoRHI's tests. To build and run those from inside the submodule, configure
it there with `-P .` too, with the Windows backend option on Windows:

```
cd RojoRHI
xmake f -m debug -y --rojorhi_backend=metal4 -P .
xmake test RojoRHITests/contract -P .
```

To build them from your own project instead, add `add_requires("catch2 3.x")` to its
`xmake.lua`, which the tests use, and run `xmake build RojoRHITests` at its root.

A build that has no xmake packages its Slang entry files with `Tools/package_shaders.py`, which
writes the libraries the `rojorhi.slang` rule does, byte for byte, by the same compiler commands:

```
python3 RojoRHI/Tools/package_shaders.py --slangc RojoRHI/ThirdParty/slang/bin/slangc \
  --module-dir RojoRHI/Shaders/RojoRHI -I Shaders/Modules --precise Lit \
  --out build/Shaders Shaders/*.slang
```

`--slangc` names your Slang compiler (`slangc.exe` on Windows; `RojoRHI/ThirdParty/slang/bin/slangc`
after `xmake setup`). Repeat `--target` per library: `null`, `vulkan`, `d3d12` or `metal4` (default:
null and vulkan; `d3d12` needs a slangc that loads DXC). `--precise NAME` is `slang.precise_files`.
`metal4` needs macOS with its Metal toolchain (`xcodebuild -downloadComponent MetalToolchain`).

`Templates/Starter/` is the quickest start: a project to copy out of the release tree, with the
build files for xmake and for CMake and a README with the steps. A CMake project adds RojoRHI
from a release tree instead; [the CMake guide](cmake-consumer.md) has both forms and its options.

`Skills/` holds three skills for a coding agent that works on your project, each a `SKILL.md`:
[starting a project](../../Skills/rojorhi-start/SKILL.md), [writing a GPU-driven
draw](../../Skills/rojorhi-gpu-driven-draw/SKILL.md) and [debugging a failed valid-usage
rule](../../Skills/rojorhi-debug-a-rule/SKILL.md). Each names its RojoRHI version, so take them
from the release tag your project pins.

## 6. Where to read next

- [The API reference](../spec/00-conventions.md), entered through its conventions chapter, then
  [fundamentals](../spec/01-fundamentals.md) for errors, labels, check tiers and threading.
- [The shader ABI](../spec/05-shader-abi.md): how a Slang shader reaches its data through the
  root block, addresses and heap indices.
- [The cost summary](../spec/A-cost-summary.md): each entry's cost on each backend.
- [The examples](../../Examples/README.md), in order: `01_HelloCompute` is headless compute,
  `02_Triangle` the first frame, and each later one adds one part of the interface.
