# RojoRHI starter

A small project that creates a device, runs one compute shader and checks what it wrote. It builds the same
code with xmake and with CMake, and it is meant to be copied: replace `Shaders/Starter.slang` and
`Source/main.cpp` with your own and keep the build files.

- `Source/main.cpp` opens a device, loads the shader library, dispatches 64 threads that each write `i * i`
  into a buffer, waits, reads the buffer back and checks all 64 values. It prints one line and exits 0, or
  prints what failed and exits 1. On the Null backend, which runs no shader, it checks everything up to the
  wait and says the values are not checked.
- `Shaders/Starter.slang` is the shader, with the root block it reads its buffer's address from.
- `xmake.lua` and `CMakeLists.txt` build it. Each compiles the shader for the configured backend and embeds the
  library in the executable as `rojoRHI::embedded::kStarterLibrary`, so the program has no code that depends on
  the build tool.

## 1. Copy it out

Copy this directory to where your project will live. **Do not build it in place:** xmake takes the outermost
directory above it that holds an `xmake.lua` as its project root, so inside a RojoRHI checkout it would build
RojoRHI instead of the starter.

```
cp -R Templates/Starter ~/projects/starter
cd ~/projects/starter
git init
```

## 2. Add RojoRHI

Mount RojoRHI as a submodule at `RojoRHI/`, check out the release tag, and commit the pin:

```
git submodule add https://github.com/AmanThuL/rojo-rhi.git RojoRHI
git -C RojoRHI checkout v1.3.3
git add .gitmodules RojoRHI
git commit -m "Add RojoRHI v1.3.3"
```

Then fetch RojoRHI's dependencies, the Slang compiler among them, from inside the submodule. The xmake build in
section 3 needs this; a CMake-only build (section 4) may skip it, because CMake fetches the Slang compiler itself, and
on d3d12 and metal4 RojoRHI's CMake fetches its own third-party pieces at configure. The `-P .` matters: without it
xmake takes your project as its root:

```
cd RojoRHI
xmake setup -P .
cd ..
```

## 3. Build and run with xmake

Name the backend; away from macOS the default is `null`. On macOS the default is `metal4`.

```
xmake f -m debug -y --rojorhi_backend=null      # runs anywhere; the values are not checked
xmake f -m debug -y --rojorhi_backend=d3d12     # Windows 11, a GPU with Direct3D 12 feature level 12_2
xmake f -m debug -y --rojorhi_backend=vulkan    # Windows 11
xmake f -m debug -y --rojorhi_backend=metal4    # macOS 26 on Apple silicon
xmake
xmake run Starter
```

`--rojorhi_d3d12_adapter=warp` runs d3d12 on Windows' software adapter, for a machine with no suitable GPU.
`-m release` builds the optimized program.

## 4. Build and run with CMake

CMake builds the starter on `null`, `d3d12` and `metal4`. It needs a Slang compiler to package the shader. The
build uses `-DSTARTER_SLANGC=<path>` when you give one, else the compiler `xmake setup -P .` above placed at
`RojoRHI/ThirdParty/slang/bin/slangc` (`slangc.exe` on Windows), else, when setup has placed none, the configure
fetches the pinned Slang into the build directory, with the DXC that a d3d12 library needs beside it on Windows,
and checks each download against its hash. `-DSTARTER_FETCH_SLANG=OFF` turns that fetch off, and the configure then
fails when it finds no compiler. A d3d12 library needs a DXC that `slangc` can load, so another `slangc` needs its
own beside it. `cmake/Slang.cmake` does the fetch, and is yours to copy into a project of your own. Python 3 runs
the packaging tools. On macOS, `metal4` needs the Metal toolchain, as the xmake build does.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DROJORHI_BACKEND=null
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows run those from a Visual Studio developer prompt, with `-DROJORHI_BACKEND=d3d12` for Direct3D 12, and
add `-DROJORHI_D3D12_ADAPTER=warp` to use the software adapter. On macOS, `-DROJORHI_BACKEND=metal4` selects Metal
4, and `MTL_DEBUG_LAYER=1` turns on Metal's debug layer for `ctest`. With a multi-configuration generator, add
`--config Debug` to the build and `-C Debug` to `ctest`.

## Where to go next

RojoRHI's guides are in the submodule once step 2 is done: `RojoRHI/docs/guides/getting-started.md` for the
concepts and the rest of the interface, `RojoRHI/docs/guides/cmake-consumer.md` for the CMake build's options,
and `RojoRHI/Examples/` for programs that draw.
