# Building RojoRHI with CMake

RojoRHI has a CMake build for a consumer that adds the library to its own CMake project from a
release tree. A consumer links one target, the static library `RojoRHI`, through its alias
`RojoRHI::RojoRHI`, built for one backend per build, as the xmake build does; the Metal 4 backend
adds a second static library, `RojoRHIMetalCpp`, which `RojoRHI` links for the consumer. A consumer
with a Dear ImGui target can also link [the adapter](#the-imgui-adapter). xmake remains the
development build: the tests and the examples build only with xmake.

The CMake build compiles four backends. `metal4`, the Metal 4 backend, builds on macOS and is the
default there. `d3d12` and `vulkan`, the D3D12 and Vulkan backends, build on Windows with MSVC, and
`vulkan` also cross-builds for [Android](cmake-android.md), with a binding of its own. `null`, the
GPU-free backend, implements the whole interface and the validation tracker, so a consumer can
compile against it and run its own checks without a GPU; it is the default off macOS, Windows
included, as in xmake. A configure for a backend of another platform fails and says so.

## Requirements

- CMake 3.22.4 or later: the first release from which every later one gives AppleClang a C++23
  mode. The generators that have run are Ninja, on Linux, macOS and Windows; Unix Makefiles, on
  Linux; Xcode, on macOS with Metal 4 only; and Visual Studio 18 2026, on Windows with D3D12 only.
- A C++23 compiler whose standard library has `std::expected` and `std::format`. The configure
  checks both by compiling a use of each under C++23, and fails, naming the compiler and what it
  lacks: Clang 18 with libstdc++ lacks `std::expected`, and GCC 12 with its libstdc++ lacks
  `std::format`. [The verification record](cmake-verification.md) names the compilers that have run.
- With Clang, link-time optimization also needs `llvm-ar` and `llvm-ranlib` of the compiler's
  version, as Ubuntu's `llvm-19` package installs them; without them the configure warns and
  Release builds without link-time optimization.
- No third-party dependency for the library on the Null backend. The other backends' are below.

### The Metal 4 backend

- macOS with Xcode 26 or later, whose macOS SDK declares the Metal 4 interface, and its AppleClang.
  A device is created only on macOS 26 or later on Apple silicon, GPU family Apple7 or newer;
  elsewhere `createDevice` returns `ErrorCategory::Unsupported`. A `CMAKE_OSX_DEPLOYMENT_TARGET`
  below 26.0 configures with a warning, since an older macOS is not verified.
- The Metal toolchain, which compiles the backend's own kernels at build time. Xcode 26 installs it
  as a separate component: `xcrun metal --version` finds it, and `xcodebuild -downloadComponent
  MetalToolchain` installs it. Without it the configure fails and names that command. The configure
  finds `metal` and `metallib` through `xcrun`, once, in the Xcode that `DEVELOPER_DIR` or
  `xcode-select` selects at that moment and for the SDK `CMAKE_OSX_SYSROOT` names, or `macosx` when
  it is unset; the build runs those tools with that SDK, so the kernels and the C++ compile with one
  Xcode, and a toolchain that moves or updates configures again. The kernels target macOS 26,
  whatever macOS builds them and whatever `CMAKE_OSX_DEPLOYMENT_TARGET` names, and the build fails
  on a kernel library whose header states another.
- metal-cpp, Apple's C++ interface to Metal. By default the configure fetches it with
  FetchContent from `https://github.com/apple/metal-cpp.git` at the commit `xmake/setup.lua`
  pins, which needs `git` and the network, and fetches again when that pin changes;
  `ROJORHI_METAL_CPP_DIR` names a checkout instead, such as the one `xmake setup` writes to
  `ThirdParty/metal-cpp` or a consumer's own. A relative path set in a consumer's `CMakeLists.txt`
  is resolved against the top-level source directory, `CMAKE_SOURCE_DIR`, the consumer's own
  project, whether RojoRHI is added with `add_subdirectory` or `FetchContent`; one given on the
  command line untyped, CMake makes absolute against the current directory (a `PATH` entry's rule),
  and typed `:STRING` it is resolved as RojoRHI resolves one set in a `CMakeLists.txt`. A checkout
  of another commit is the consumer's choice; the pinned one is the one RojoRHI is tested with.
- The frameworks Metal, MetalFX, QuartzCore, Foundation and CoreGraphics reach the consumer's link
  through `RojoRHI::RojoRHI`; nothing else is linked by hand.

The build adds a second static library, `RojoRHIMetalCpp`, which `RojoRHI` links: the one unit that
defines metal-cpp's Objective-C class and selector tables, of which a binary holds exactly one. A
consumer that calls metal-cpp itself compiles no `*_PRIVATE_IMPLEMENTATION` unit of its own, links
these tables, and uses the same metal-cpp checkout, passed as `ROJORHI_METAL_CPP_DIR`. metal-cpp's
headers stay private to RojoRHI, so the public header remains free of them.

### The D3D12 backend

- Windows with MSVC, building for x64; the configure refuses another architecture and any compiler
  CMake does not count as MSVC. clang-cl, which it counts, is admitted and has not been verified.
  The Windows SDK is the one Visual Studio's developer environment selects; only 10.0.28000 has been
  verified. The Visual Studio generator needs CMake 3.24 or later, the first to mark the third-party
  headers external: with an earlier one the configure warns, and with `ROJORHI_WARNINGS_AS_ERRORS`
  fails. A device is created only on Windows 11 (build 22000) or later, on an adapter that meets the
  hardware floor (feature level 12_2, Shader Model 6.6, resource binding tier 3 and enhanced
  barriers among it) or on WARP; elsewhere `createDevice` returns `ErrorCategory::Unsupported`.
- The Agility SDK (headers and runtime), WARP, the DXC that compiles the backend's kernels, and the
  FidelityFX API headers, with its runtime DLLs. `ROJORHI_D3D12_THIRDPARTY_DIR` names a directory
  laid out as `xmake setup` lays out `ThirdParty/` on Windows: `agility/include/`, `agility/bin/`
  (`D3D12Core.dll`, `d3d12SDKLayers.dll`), `warp/bin/d3d10warp.dll`, `dxc/bin/x64/` (`dxc.exe`,
  `dxcompiler.dll`, `dxil.dll`), `fidelityfx/include/` and `fidelityfx/bin/`; a relative path is
  resolved as `ROJORHI_METAL_CPP_DIR`'s is, and a consumer that replaces its files in place builds
  afresh. Left empty, the configure fetches each piece, from where `xmake setup` fetches it and
  checked by the SHA-256 `xmake/setup.lua` pins, into `_deps/rojorhi_d3d12_thirdparty-<id>` of the
  build directory, `<id>` naming the pins: a changed pin is a new directory, so the build recompiles
  against it. That needs the network once per pin.
- The configure checks that every file the build reads is there and runs `dxc.exe --version`. The
  kernels compile as xmake compiles them (`-T cs_6_6 -E main -HV 2021 -WX`); the pinned DXC signs
  with its internal validator, and `dxil.dll` is required only for the layout. The system libraries
  `d3d12`, `dxgi`, `dxguid`, `user32`, `shell32` and `ole32` reach the link through the target.

**The runtime beside the executable.** The backend loads the Agility SDK runtime from `D3D12\`
beside the process's executable through the SDK's device factory
(`ID3D12SDKConfiguration1::CreateDeviceFactory`), never through the `D3D12SDKVersion` and
`D3D12SDKPath` exports, so the executable defines neither. For running from the build directory,
`rojorhi_d3d12_copy_runtime(<target>)` stages the development and test layout, as xmake's
`rojorhi.d3d12_runtime` rule does: `D3D12Core.dll` and `d3d12SDKLayers.dll` into `D3D12\`, and
`d3d10warp.dll` and the FidelityFX loader and upscaler DLLs, when present, beside the executable.

```cmake
add_executable(MyRenderer main.cpp)
target_link_libraries(MyRenderer PRIVATE RojoRHI::RojoRHI)
rojorhi_d3d12_copy_runtime(MyRenderer)
```

It adds a target, `<target>_rojorhi_d3d12_runtime`, that runs on every build, copies each file that
is missing or differs, and removes a staged FidelityFX DLL whose source is gone (the backend lists
FSR only when the loader loads). On another backend it does nothing. **What a release ships is not
that layout.** Microsoft's Agility SDK guide: ship `D3D12Core.dll` in the folder structure declared
as the SDK path, here `D3D12\` beside the executable, and remove the debug layer,
`D3D12SDKLayers.dll`, from the installer. WARP 1.0.21's licence is "for testing purposes only", for
use "to develop and test your applications", and does not permit distributing it, so `d3d10warp.dll`
is not shipped. AMD's licence lets the FidelityFX DLLs be redistributed in binary form if the
redistribution reproduces its copyright notice, permission notice, disclaimers and notices
(`fidelityfx/license.md`). `ROJORHI_D3D12_ADAPTER` and `ROJORHI_D3D12_DEBUG` are compiled into the
library with the values and defaults of xmake's options (Options, below); the library reads no
environment variable.

### The Vulkan backend

- Windows with MSVC, building for x64, with D3D12's rule for the compiler, or the NDK for
  [Android](cmake-android.md), which is not a supported platform. A device needs Windows 11, or a
  `sets` build on Android, and a GPU and driver that meet the hardware floor; elsewhere
  `createDevice` returns `ErrorCategory::Unsupported`. The backend loads the system's loader, `vulkan-1.dll` or Android's
  `libvulkan.so`, at run time, so the build links no Vulkan library and needs no Vulkan SDK. xmake
  also compiles this backend for x86-64 Linux, where no device opens; the CMake build does not.
- The Vulkan headers. Left empty, `ROJORHI_VULKAN_HEADERS_DIR` has the configure fetch the commit
  `xmake/setup.lua` pins from `https://github.com/KhronosGroup/Vulkan-Headers.git` into
  `_deps/rojorhi_vulkan_headers-<id>` of the build directory, which needs `git` and the network, and
  check on every configure that the checkout is at that commit with no tracked file modified. A
  directory named there, one that holds `include/vulkan/`, such as the `ThirdParty/vulkan-headers`
  that `xmake setup` writes, is used as it is; a relative path is resolved as
  `ROJORHI_METAL_CPP_DIR`'s is.
- In a Debug build, the default of `ROJORHI_VULKAN_DEBUG`, `mode`, enables the Khronos validation
  layer, which the Vulkan SDK installs. Without the layer `createDevice` returns `Unsupported`;
  configure with `-DROJORHI_VULKAN_DEBUG=off`.

## Adding RojoRHI to a project

Either form builds RojoRHI as part of the consumer's own build, with the consumer's compiler and
build type. With the release tree checked out inside the project, as a submodule pinned to a tag:

```cmake
cmake_minimum_required(VERSION 3.22.4)
project(MyRenderer LANGUAGES CXX)

set(ROJORHI_BACKEND null CACHE STRING "Backend for RojoRHI")
add_subdirectory(RojoRHI EXCLUDE_FROM_ALL)

add_executable(MyRenderer main.cpp)
target_link_libraries(MyRenderer PRIVATE RojoRHI::RojoRHI)

include(CheckIPOSupported)
check_ipo_supported(RESULT my_renderer_ipo LANGUAGES CXX)
if(my_renderer_ipo)
    set_property(TARGET MyRenderer PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
```

Or fetched at configure time from a release tag with FetchContent, in place of the
`add_subdirectory` line. `v1.x.y` stands for a release that carries `CMakeLists.txt` at its root;
an earlier release builds with xmake only.

```cmake
include(FetchContent)
FetchContent_Declare(RojoRHI
    GIT_REPOSITORY https://github.com/AmanThuL/rojo-rhi.git
    GIT_TAG v1.x.y
    GIT_SHALLOW TRUE)
set(ROJORHI_BACKEND null CACHE STRING "Backend for RojoRHI")
FetchContent_MakeAvailable(RojoRHI)
```

Unlike the `add_subdirectory` form, this one leaves RojoRHI's targets in the parent's `all` build,
since `FetchContent_Declare` takes `EXCLUDE_FROM_ALL` only from CMake 3.28. Both examples build
RojoRHI because `MyRenderer` links it; a parent whose renderer is optional builds RojoRHI with the
FetchContent form even when no default target needs it.

`RojoRHI::RojoRHI` carries the public include directory, so the consumer includes `<rojoRHI/RHI.h>`,
and the C++23 requirement, as `cxx_std_23`. Its private include directory and its warning flags stay
on the library: they never reach the consumer's sources, and nothing turns the consumer's warnings
into errors. Nor do the directories of the consumer's `include_directories()` reach the library's
sources, so another SDK's headers cannot stand in for the ones its backend selects. The library is compiled position-independent, so a shared library or plugin can link
it, unless the consumer sets `CMAKE_POSITION_INDEPENDENT_CODE` before adding RojoRHI, whose value it
then takes. A consumer that compiles its own code with `-Wextra` on GCC, or on Clang 19 and later,
gets the same warning on descriptors written the documented way, with designated initializers that
name only what differs; `-Wno-missing-field-initializers` on GCC and
`-Wno-missing-designated-field-initializers` on Clang turn it off, as RojoRHI's own build does.

## Options

| Option | Default | Meaning |
|---|---|---|
| `ROJORHI_BACKEND` | `metal4` on a macOS host, `null` elsewhere, as in xmake | The backend compiled into RojoRHI: `null` builds everywhere, `metal4` on macOS, `d3d12` and `vulkan` on Windows with MSVC, and `vulkan` on Android arm64-v8a or x86_64. |
| `ROJORHI_METAL_CPP_DIR` | empty | A metal-cpp checkout for the `metal4` backend, relative to `CMAKE_SOURCE_DIR` when not absolute; empty fetches the commit `xmake/setup.lua` pins. |
| `ROJORHI_D3D12_THIRDPARTY_DIR` | empty | The `d3d12` backend's third-party directory, laid out as `xmake setup` lays out `ThirdParty/`, relative to `CMAKE_SOURCE_DIR` when not absolute; empty fetches the pins of `xmake/setup.lua`. |
| `ROJORHI_D3D12_ADAPTER` | `hardware` | The adapter a `d3d12` build creates its device on: `hardware`, the first high-performance hardware adapter that meets the floor, or `warp`, the software rasterizer, for a machine with no GPU. |
| `ROJORHI_D3D12_DEBUG` | `mode` | The D3D12 debug features a `d3d12` build enables: `mode`, the debug layer and DRED in Debug builds and nothing in Release; `off`; `layer`, the debug layer and DRED; or `gbv`, the debug layer, GPU-based validation and DRED. |
| `ROJORHI_VULKAN_HEADERS_DIR` | empty | A Vulkan-Headers checkout for the `vulkan` backend, relative to `CMAKE_SOURCE_DIR` when not absolute; empty fetches the commit `xmake/setup.lua` pins. |
| `ROJORHI_VULKAN_DEBUG` | `mode` | The Vulkan debug features a `vulkan` build enables, compiled in as xmake's `rojorhi_vulkan_debug`: `mode`, the validation layer in Debug builds and nothing in Release; `off`; `layer`; or `sync`, the layer with synchronization validation. |
| `ROJORHI_VULKAN_BINDING` | `sets` on Android, `heap` elsewhere | How a `vulkan` build binds, as xmake's `rojorhi_vulkan_binding`: `heap` or [`sets`](cmake-android.md#the-binding), a test configuration off Android. |
| `ROJORHI_IMGUI_TARGET` | empty | The consumer's Dear ImGui target, which declares [the adapter](#the-imgui-adapter); empty declares none. |
| `ROJORHI_IMGUI` | `OFF` | `ON` fails the configure when `ROJORHI_IMGUI_TARGET` names no target. |
| `ROJORHI_SLANGC` | empty | The Slang compiler for the adapter's shader; a relative path is resolved against `CMAKE_SOURCE_DIR`, but one given on the command line untyped, CMake makes absolute against the current directory first, as for `ROJORHI_METAL_CPP_DIR`. |
| `ROJORHI_FETCH_SLANG` | `ON` | Fetches the pinned Slang for the adapter when no compiler is named or set up. |
| `ROJORHI_LTO` | `ON` | Compiles RojoRHI with link-time optimization in Release builds; `OFF` turns it off on RojoRHI in every build type, whatever `CMAKE_INTERPROCEDURAL_OPTIMIZATION` the consumer sets. |
| `ROJORHI_WARNINGS_AS_ERRORS` | `OFF` | Fails the build of RojoRHI's own sources on a warning. |

A consumer sets an option before `add_subdirectory` or `FetchContent_MakeAvailable`, as a cache
entry, as above, or on the command line with `-DROJORHI_BACKEND=null`. The examples above set
`null`; a renderer on macOS sets `metal4`, or leaves the option unset there, and one on Windows sets
`d3d12` or `vulkan`. `Templates/Starter/` is a project to copy out of a release tree that builds with
xmake and with CMake, on `null`, `d3d12`, `vulkan` and `metal4`.

## The ImGui adapter

`RojoRHIImGui`, alias `RojoRHI::RojoRHIImGui`, is the Dear ImGui renderer of `Adapters/ImGui/`,
with the header `<rojoRHI/ImGuiAdapter.h>`. It compiles against the consumer's own ImGui target,
which must exist before RojoRHI is added and whose name `ROJORHI_IMGUI_TARGET` gives:

```cmake
set(ROJORHI_IMGUI_TARGET DearImGui) # the consumer's own target, declared above with add_library
add_subdirectory(RojoRHI EXCLUDE_FROM_ALL)
target_link_libraries(MyRenderer PRIVATE RojoRHI::RojoRHIImGui)
```

With the name empty, or naming no target, there is no adapter and no error, unless `ROJORHI_IMGUI`
is `ON`. The adapter needs Dear ImGui's docking branch at `IMGUI_VERSION_NUM` 19275 (1.92.8 WIP) or
later, and fails to compile without it; RojoRHI is tested with the commit `imgui_pin` of
`xmake/setup.lua`. It also needs Python 3.9 or later and a Slang compiler to package its shader into
`ImGuiShaders.h` in the build directory, byte for byte the header xmake writes. The compiler is
`ROJORHI_SLANGC`, else the one `xmake setup` placed in `ThirdParty/slang`, else, with
`ROJORHI_FETCH_SLANG` on, the pinned one, downloaded into the build directory (DXC too on Windows).

## Build types

- **Debug** leaves `NDEBUG` undefined: every valid-usage check is compiled in and misuse of the
  interface is fatal, and `DeviceDesc::validation` runs the validation tracker. The tracker is the
  same on every backend; on Metal 4 it is independent of the Metal debug layer, which
  `MTL_DEBUG_LAYER=1` turns on for the process, and on D3D12 of the D3D12 debug layer, which
  `ROJORHI_D3D12_DEBUG` compiles in: with its default, `mode`, in Debug builds alone.
- **Release**, and CMake's `RelWithDebInfo` and `MinSizeRel`, define `NDEBUG`: the checks are
  compiled out, and `createDevice` with `DeviceDesc::validation` set returns
  `ErrorCategory::Unsupported`.

The consumer and the library must agree on `NDEBUG`, because the public header has an inline entry
that is empty in Release builds. Both forms above build RojoRHI with the consumer's build type, so
they agree unless a target overrides the definition. The consumer project below checks it: it
requests a validating device, which must be created when its own `NDEBUG` is undefined and refused
with `ErrorCategory::Unsupported` when it is defined.

## Link-time optimization

RojoRHI's Release objects are compiled for link-time optimization, so a call into the library, such
as `Device::capabilities`, inlines into its caller: ThinLTO with Clang, GCC's LTO with GCC, `/GL`
with `/LTCG` with MSVC. The inlining is meant for a consumer target that links with link-time
optimization too, so a consumer sets `INTERPROCEDURAL_OPTIMIZATION_RELEASE` on each Release target
that links RojoRHI where `check_ipo_supported` allows it, as the example above does. A target
without it still links and runs, since `RojoRHI::RojoRHI` passes Clang's link-time optimization flag
to every Release link made through Clang's GNU-style driver, and CI builds and runs such a consumer
with each compiler it uses; its calls into the library may then not inline. A consumer whose linker
cannot read link-time-optimized objects configures with `-DROJORHI_LTO=OFF`.

## What the CMake build does not build

- **The tests and the examples**, which build with xmake only.
- **A consumer's shader libraries.** `Tools/package_shaders.py` packages them without xmake, given a
  Slang compiler. `CMake/Slang.cmake` resolves or fetches one, and `CMake/EmbedShader.cmake`
  packages a shader and embeds it in a header, as `Templates/Starter/` shows.

## The consumer project

`Tests/CMake/Consumer/` is a consumer written as a project outside the tree would be: it adds a
RojoRHI tree with `add_subdirectory`, checks the `NDEBUG` agreement above, creates a device, reads
one capability and destroys it. CI copies it out of the tree, builds it against the tree in Debug and
Release, and in Release also with `-DROJORHI_CONSUMER_IPO=OFF`, which leaves link-time optimization
off its target, and runs each. With `-DROJORHI_CONSUMER_IMGUI_DIR=<imgui checkout>` it declares an
ImGui target, links the adapter and runs its `init`. On Metal 4 it needs a Mac that meets the floor:

```
cp -R Tests/CMake/Consumer /tmp/consumer
cmake -S /tmp/consumer -B /tmp/consumer-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DROJORHI_DIR=$PWD
cmake --build /tmp/consumer-build
ctest --test-dir /tmp/consumer-build --output-on-failure
```

For Metal 4, add `-DROJORHI_BACKEND=metal4` to the configure and set `MTL_DEBUG_LAYER=1` for `ctest`.

For D3D12, the same commands from a Visual Studio developer prompt, with `xcopy /e /i` in place of
`cp -R` and `-DROJORHI_BACKEND=d3d12`, fetch the third-party pieces, stage the runtime beside the
consumer and check it there, and in Debug turn the debug layer on; `-DROJORHI_D3D12_ADAPTER=warp`
runs it on WARP instead of the GPU. With `-DROJORHI_BACKEND=vulkan` they fetch the Vulkan headers
and create the device on the GPU, in Debug under the validation layer.

The library alone: `cmake -S . -B build/cmake -DROJORHI_BACKEND=null`, `cmake --build build/cmake`.

## What has been verified

[The verification record](cmake-verification.md) names, for each backend, the toolchains and
machines the CMake build has run on and what has not run yet.
