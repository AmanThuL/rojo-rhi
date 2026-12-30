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
git -C RojoRHI checkout v1.5.1
git add .gitmodules RojoRHI
git commit -m "Add RojoRHI v1.5.1"
```

Then fetch RojoRHI's dependencies, the Slang compiler among them, from inside the submodule. The xmake build in
section 3 needs this; a CMake-only build (section 4) may skip it, because CMake fetches the Slang compiler itself, and
on d3d12, vulkan and metal4 RojoRHI's CMake fetches its own third-party pieces at configure. The `-P .` matters: without it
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

CMake builds the starter on `null`, `d3d12`, `vulkan` and `metal4`. It needs a RojoRHI from the same revision as the
starter, 1.4.0 or later, and the configure says so when `RojoRHI/` is older. It needs a Slang compiler to package the
shader. The build uses `-DSTARTER_SLANGC=<path>` when you give one, else the compiler `xmake setup -P .` above placed at
`RojoRHI/ThirdParty/slang/bin/slangc` (`slangc.exe` on Windows), else, when setup has placed none, the configure
fetches the pinned Slang into the build directory, with the DXC that a d3d12 library needs beside it on Windows,
and checks each download against its hash. `-DSTARTER_FETCH_SLANG=OFF` turns that fetch off, and the configure then
fails when it finds no compiler. A d3d12 library needs a DXC that `slangc` can load, so another `slangc` needs its
own beside it. `RojoRHI/CMake/Slang.cmake` does the fetch, and `RojoRHI/CMake/EmbedShader.cmake` packages and embeds a
shader; a project of your own includes both as this one does. Python 3.9 or later runs the packaging tools. On macOS,
`metal4` needs the Metal toolchain, as the xmake build does.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DROJORHI_BACKEND=null
cmake --build build
ctest --test-dir build --output-on-failure
```

On Windows run those from a Visual Studio developer prompt, with `-DROJORHI_BACKEND=d3d12` for Direct3D 12, and
add `-DROJORHI_D3D12_ADAPTER=warp` to use the software adapter; or `-DROJORHI_BACKEND=vulkan` for Vulkan, whose
Debug build needs the Vulkan SDK's validation layer unless `-DROJORHI_VULKAN_DEBUG=off`. On macOS, `-DROJORHI_BACKEND=metal4` selects Metal
4, and `MTL_DEBUG_LAYER=1` turns on Metal's debug layer for `ctest`. With a multi-configuration generator, add
`--config Debug` to the build and `-C Debug` to `ctest`.

To cross-build for Android, on `null` or `vulkan`, add the NDK's toolchain file and an ABI, `arm64-v8a` or
`x86_64`, to the configure, as `RojoRHI/docs/guides/cmake-android.md` shows. The project sets up
no Android launcher for `ctest`, so copy the program to a device and run it there, or build the app of
section 5. A `vulkan` build for Android uses the `sets` binding, packages the shader for it, and opens
a device only on a GPU and driver that meet Android's floor. Android is not a supported platform.

## 5. Build an Android app with Gradle

`Android/` builds the same `CMakeLists.txt` and `main.cpp` into an app with no window: a
`NativeActivity` that runs `main`, sends what it prints to logcat under the tag `rojorhi`, and
finishes. It holds `arm64-v8a` and `x86_64`. Android is not a supported platform.

It needs:

- Gradle 9.9.4. The starter carries no Gradle wrapper.
- A JDK that Gradle runs on (JDK 25 was used).
- The Android SDK, with platform `android-37.2` and build-tools 37.0.0, named by `ANDROID_HOME` or by
  `sdk.dir` in `Android/local.properties`. Gradle installs neither.
- CMake 4.4.0 and Ninja, on `PATH` or named by `cmake.dir` in `Android/local.properties`.
- NDK r30 (30.0.16248370). `xmake setup -P . --android`, run inside `RojoRHI/` on macOS or Windows,
  fetches it to `RojoRHI/ThirdParty/android-ndk`, with the validation layer. Otherwise install it
  in the SDK.

```
gradle -p Android :app:assembleDebug                          # vulkan
gradle -p Android :app:assembleDebug -PROJORHI_BACKEND=null
adb install -r Android/app/build/outputs/apk/debug/app-debug.apk
adb shell am start -n org.rojorhi.starter/android.app.NativeActivity
adb logcat -s rojorhi
```

`-PROJORHI_DIR=<tree>` names a RojoRHI elsewhere; a relative path is taken from `Android/`. A Debug
`vulkan` build packages the validation layer from `RojoRHI/ThirdParty/android-layers/` when it is
there for both ABIs, and otherwise builds with `ROJORHI_VULKAN_DEBUG=off`; the build says which.
`:app:assembleRelease` builds with link-time optimization and leaves the APK unsigned. `main` runs on
the app's native thread while Android waits for it, so a program that runs for long needs an event
loop of its own, as `RojoRHI/Examples/02_Triangle` has. The build renames `main`, so write
it as `int main()` and end it with a `return`: with parameters it does not link, and without the
`return` it runs off its end after a warning.

## Where to go next

RojoRHI's guides are in the submodule once step 2 is done: `RojoRHI/docs/guides/getting-started.md` for the
concepts and the rest of the interface, `RojoRHI/docs/guides/cmake-consumer.md` for the CMake build's options,
and `RojoRHI/Examples/` for programs that draw.
