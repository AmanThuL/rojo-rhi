# Building RojoRHI with CMake

RojoRHI has a CMake build for a consumer that adds the library to its own CMake project from a
release tree. A consumer links one target, the static library `RojoRHI`, through its alias
`RojoRHI::RojoRHI`, built for one backend per build, as the xmake build does; the Metal 4 backend
adds a second static library, `RojoRHIMetalCpp`, which `RojoRHI` links for the consumer. xmake remains the
development build: the tests, the ImGui adapter, the examples and the shader packaging build only
with xmake.

The CMake build compiles three backends. `metal4`, the Metal 4 backend, builds on macOS and is the
default there. `d3d12`, the D3D12 backend, builds on Windows with MSVC. `null`, the GPU-free
backend, implements the whole interface and the validation tracker, so a consumer can compile
against the interface and run its own GPU-free checks without a GPU; it is the default off macOS,
Windows included, as in xmake. A configure for a backend of another platform fails and says so.

## Requirements

- CMake 3.22.4 or later: the first release from which every later one gives AppleClang a C++23
  mode. The generators that have run are Ninja, on Linux, macOS and Windows; Unix Makefiles, on
  Linux; Xcode, on macOS with the Metal 4 backend only; and Visual Studio 18 2026, on Windows with
  the D3D12 backend only.
- A C++23 compiler whose standard library has `std::expected` and `std::format`. The configure
  checks both by compiling a use of each under C++23, and fails, naming the compiler and what it
  lacks: Clang 18 with libstdc++ lacks `std::expected`, and GCC 12 with its libstdc++ lacks
  `std::format`. Verified in Debug and Release on Ubuntu 24.04 with GCC 13 and with Clang 19, both
  on libstdc++; on macOS with AppleClang 21.0; and on Windows with MSVC 19.52. clang-cl has not
  run.
- With Clang, link-time optimization also needs `llvm-ar` and `llvm-ranlib` of the compiler's
  version, as Ubuntu's `llvm-19` package installs them; without them the configure warns and
  Release builds without link-time optimization.
- No third-party dependency for the Null backend. The Metal 4 and D3D12 backends' are below.

### The Metal 4 backend

- macOS with Xcode 26 or later, whose macOS SDK declares the Metal 4 interface, and its
  AppleClang. A device is created only on macOS 26 or later on Apple silicon, GPU family Apple7
  or newer; elsewhere `createDevice` returns `ErrorCategory::Unsupported`. A
  `CMAKE_OSX_DEPLOYMENT_TARGET` below 26.0 configures with a warning, since an older macOS is not
  verified.
- The Metal toolchain, which compiles the backend's own kernels at build time. Xcode 26 installs
  it as a separate component: `xcrun metal --version` finds it, and
  `xcodebuild -downloadComponent MetalToolchain` installs it. Without it the configure fails and
  names that command. The configure finds `metal` and `metallib` through `xcrun`, once, in the
  Xcode that `DEVELOPER_DIR` or `xcode-select` selects at that moment and for the SDK
  `CMAKE_OSX_SYSROOT` names, or `macosx` when it is unset; the build runs those tools with that
  SDK, so the kernels and the C++ compile with one Xcode, and a toolchain that moves or updates
  configures again.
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
into errors. The library is compiled position-independent, so a shared library or plugin can link
it, unless the consumer sets `CMAKE_POSITION_INDEPENDENT_CODE` before adding RojoRHI, whose value it
then takes. A consumer that compiles its own code with `-Wextra` on GCC, or on Clang 19 and later,
gets the same warning on descriptors written the documented way, with designated initializers that
name only what differs; `-Wno-missing-field-initializers` on GCC and
`-Wno-missing-designated-field-initializers` on Clang turn it off, as RojoRHI's own build does.

## Options

| Option | Default | Meaning |
|---|---|---|
| `ROJORHI_BACKEND` | `metal4` on a macOS host, `null` elsewhere, as in xmake | The backend compiled into RojoRHI: `null` builds everywhere, `metal4` on macOS and `d3d12` on Windows with MSVC. |
| `ROJORHI_METAL_CPP_DIR` | empty | A metal-cpp checkout for the `metal4` backend, relative to `CMAKE_SOURCE_DIR` when not absolute; empty fetches the commit `xmake/setup.lua` pins. |
| `ROJORHI_D3D12_THIRDPARTY_DIR` | empty | The `d3d12` backend's third-party directory, laid out as `xmake setup` lays out `ThirdParty/`, relative to `CMAKE_SOURCE_DIR` when not absolute; empty fetches the pins of `xmake/setup.lua`. |
| `ROJORHI_D3D12_ADAPTER` | `hardware` | The adapter a `d3d12` build creates its device on: `hardware`, the first high-performance hardware adapter that meets the floor, or `warp`, the software rasterizer, for a machine with no GPU. |
| `ROJORHI_D3D12_DEBUG` | `mode` | The D3D12 debug features a `d3d12` build enables: `mode`, the debug layer and DRED in Debug builds and nothing in Release; `off`; `layer`, the debug layer and DRED; or `gbv`, the debug layer, GPU-based validation and DRED. |
| `ROJORHI_LTO` | `ON` | Compiles RojoRHI with link-time optimization in Release builds; `OFF` turns it off on RojoRHI in every build type, whatever `CMAKE_INTERPROCEDURAL_OPTIMIZATION` the consumer sets. |
| `ROJORHI_WARNINGS_AS_ERRORS` | `OFF` | Fails the build of RojoRHI's own sources on a warning. |

A consumer sets an option before `add_subdirectory` or `FetchContent_MakeAvailable`, as a cache
entry, as above, or on the command line with `-DROJORHI_BACKEND=null`. The examples above set
`null`; a renderer on macOS sets `metal4`, or leaves the option unset there, and one on Windows sets
`d3d12`. `Templates/Starter/` is a project to copy out of a release tree that builds with xmake and
with CMake, on `null`, `d3d12` and `metal4`.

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

- **The tests.** `RojoRHITests` builds with xmake only.
- **The ImGui adapter**, `RojoRHIImGui`. It needs an ImGui target and the Slang shader rule, and
  it has no CMake target yet.
- **The examples and the shader libraries.** The xmake rules compile and package shaders;
  `Tools/package_shaders.py` packages them for `null`, `vulkan`, `d3d12` and `metal4` (a macOS host with the Metal toolchain) without
  xmake, given a Slang compiler: copy the Starter's `cmake/Slang.cmake`, which fetches and checks the `xmake/setup.lua` pin, or name your own.

## The consumer project

`Tests/CMake/Consumer/` is a consumer written as a project outside the tree would be: it adds a
RojoRHI tree with `add_subdirectory`, checks the `NDEBUG` agreement above, creates a device, reads
one capability and destroys it. CI
copies it out of the tree, builds it against the tree in Debug and Release, and in Release also with
`-DROJORHI_CONSUMER_IPO=OFF`, which leaves link-time optimization off its target, and runs each. On
Metal 4 it creates its device on the GPU, so it runs only on a Mac that meets the floor above:

```
cp -R Tests/CMake/Consumer /tmp/consumer
cmake -S /tmp/consumer -B /tmp/consumer-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DROJORHI_DIR=$PWD
cmake --build /tmp/consumer-build
ctest --test-dir /tmp/consumer-build --output-on-failure
```

For Metal 4, the same commands with the backend named and the debug layer on:

```
cmake -S /tmp/consumer -B /tmp/consumer-metal4 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DROJORHI_BACKEND=metal4 -DROJORHI_DIR=$PWD
cmake --build /tmp/consumer-metal4
MTL_DEBUG_LAYER=1 ctest --test-dir /tmp/consumer-metal4 --output-on-failure
```

For D3D12, the same commands from a Visual Studio developer prompt, with `xcopy /e /i` in place of
`cp -R` and `-DROJORHI_BACKEND=d3d12`, fetch the third-party pieces, stage the runtime beside the
consumer and check it there, and in Debug turn the debug layer on; `-DROJORHI_D3D12_ADAPTER=warp`
runs it on WARP instead of the GPU.

The library alone configures and builds from the tree's root:

```
cmake -S . -B build/cmake -G Ninja -DCMAKE_BUILD_TYPE=Debug -DROJORHI_BACKEND=null
cmake --build build/cmake
```

## What has been verified

- **Null**: the platforms and compilers under Requirements, with Ninja on Linux, macOS and
  Windows and Unix Makefiles on Linux, by the project's own CI on macOS and Windows, this
  repository's CI on Ubuntu, and local runs.
- **Metal 4**: the project's own CI on macOS, on an Apple M4 Pro with AppleClang 21.0, CMake 4.4
  and Ninja, builds the library from a release tree in Debug and Release with warnings as
  errors, once with metal-cpp fetched and once with `ROJORHI_METAL_CPP_DIR`, and builds the
  consumer in Debug, Release and Release without link-time optimization, each run on the GPU under
  `MTL_DEBUG_LAYER=1`. This repository's hosted macOS job compiles and links them without running
  them, from the first release that carries this build. By hand on the same Mac, with macOS 27.2,
  Xcode 27.2, CMake 4.4 and Ninja 1.13, each run on the GPU under `MTL_DEBUG_LAYER=1`:
  - the consumer from a release tree with Ninja, in Debug and Release;
  - the Xcode generator, in Debug and Release, with one kernel edited and rebuilt incrementally;
  - a parent project that adds RojoRHI through `FetchContent`, with Ninja and with Xcode.

  Under Xcode, a Release build logs a libtool warning that one object file has no symbols, which is
  harmless. Switching configuration compiles the kernels again once. On that Mac, Xcode used
  the SDK's macOS version as the deployment target. Every Metal 4 run used CMake 4.4. Cases still
  to verify include the CMake 3.22.4 floor with Metal 4, a configure with a deployment target
  below macOS 26 that shows its warning, the Unix Makefiles generator on macOS, a relative
  `ROJORHI_METAL_CPP_DIR`, a `CMAKE_OSX_SYSROOT` other than the default, a Metal toolchain that
  moves after the configure, and a consumer that calls metal-cpp itself.
- **D3D12**: by hand on a Windows machine with an NVIDIA GeForce RTX 3080 Ti on driver 621.14,
  MSVC 19.52 and the Windows SDK 10.0.28000, from a release tree. With
  CMake 3.23.3 and Ninja 1.10: the library in Debug and Release with warnings as errors, once with
  the third-party pieces fetched (byte for byte those `xmake setup` fetches) and once with
  `ROJORHI_D3D12_THIRDPARTY_DIR`, with link-time optimization in every Release compile; and the
  consumer, given a `ThirdParty/` that `xmake setup` filled, run on the GPU in Debug under the debug
  layer, in Release and in Release without link-time optimization, and on WARP in Debug. With CMake
  4.3 and the Visual Studio 18 2026 generator: the library and the consumer in Debug and Release,
  the consumer run on the GPU in both. The project's own CI on Windows runs the Ninja set; this
  repository's hosted Windows job compiles it with Visual Studio, from the first release with
  this build. A second run there: `kFillKernel` byte for byte xmake's, and the consumer in Debug on
  the GPU with `gbv` and a relative `:STRING` third-party path. Not yet run: another GPU or vendor,
  clang-cl, `ROJORHI_D3D12_DEBUG` `off` or `layer`, and `FetchContent` with `d3d12`.
