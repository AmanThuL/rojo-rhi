# What the CMake build has run on

The record behind [the CMake build's guide](cmake-consumer.md): for each backend, what has been
built and run, and what has not.

- **Null**: in Debug and Release on Ubuntu 24.04 with GCC 13 and with Clang 19, both on libstdc++,
  on macOS with AppleClang 21.0, and on Windows with MSVC 19.52, with Ninja on Linux, macOS and
  Windows and Unix Makefiles on Linux, by the project's own CI on macOS and Windows, this
  repository's CI on Ubuntu, and local runs. clang-cl has not run.
- **The ImGui adapter**: by hand on a Windows machine, MSVC 19.52, CMake 3.23.3 and Ninja, from the
  source tree with warnings as errors, against a consumer's target of the pinned Dear ImGui: built in
  Debug and Release on `null`, `d3d12` and `vulkan`, its `init` run on `null` alone, and each
  backend's `ImGuiShaders.h` byte for byte xmake's. The `cmake-build` CI job builds it on `null` from
  a release tree and runs that `init`. Not yet run: `metal4`, any `init` on a GPU, and `FetchContent`
  or the Visual Studio generator with the adapter.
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
  moves after the configure, and a consumer that calls metal-cpp itself. A kept build folder
  compiles its kernels and a packaged shader again once after a change of the compiler's or the
  SDK's version, which this repository's tests check with mock tools; no Xcode update has yet run
  it.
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
- **Vulkan**: by hand on a Windows machine, MSVC 19.52, the Windows SDK 10.0.28000, CMake 3.23.3
  and Ninja 1.10, from the source tree: the library in Debug and Release with warnings as errors,
  once with the headers fetched and once with `ROJORHI_VULKAN_HEADERS_DIR`, with link-time
  optimization in every Release compile, and the consumer built in Debug, Release and Release
  without link-time optimization, each consumer then run on an NVIDIA GeForce RTX 3080 Ti, driver
  621.14 (Debug under the validation layer), with the Vulkan Starter's compute dispatch in Debug.
  `off`, `layer` and `sync` each reach every compile of the library. The project's own CI on Windows builds from a release tree the library in Debug and the
  consumer in all three of those, and runs each consumer on the GPU, in Debug under the validation
  layer. Not yet run: another GPU or vendor, clang-cl, the Visual Studio generator and
  `FetchContent` with `vulkan`.
- **Android**: cross-built by hand on an Apple silicon Mac with macOS 27.3, NDK r30 (30.0.16248370,
  Clang 21.0) and its toolchain file, `android-34`, CMake 4.4.0 and Ninja 1.13.2, from the source
  tree, each for `arm64-v8a` and `x86_64`:
  - the library on `null` and `vulkan` in Debug and Release with warnings as errors, with link-time
    optimization in every Release compile, and on `vulkan` once with the headers fetched and
    otherwise with `ROJORHI_VULKAN_HEADERS_DIR`;
  - on both backends, the consumer in Debug, Release and Release without link-time optimization, and
    the Starter in Debug and Release, once with the Slang it fetches;
  - on both backends, the consumer with the ImGui adapter in Debug and Release.

  With CMake 3.22.4, built from its source tag, for `arm64-v8a` on `vulkan`: the library in Debug
  and Release, and the consumer and the Starter in Release. The configure warns, and these Release
  builds have no link-time optimization.

  The `arm64-v8a` consumer and Starter on `null`, in each of those builds with CMake 4.4.0, ran to
  the end on the Android emulator (API 37). On `vulkan` with the `sets` binding, built again with
  warnings as errors and run there on 2026-12-23, so did the consumer with the ImGui adapter in
  Debug, Release and Release without link-time optimization, and the Starter in Debug and Release.
  In a Release `heap` build each exits 1 with `createDevice`'s message that Android takes the `sets`
  binding. The `x86_64` builds have not run. Not yet built: from a Windows or Linux host, with
  an NDK other than r30 and r27d (below) or another platform, or through CMake's own Android support
  in place of the NDK's toolchain file.

  With NDK r27d (27.3.13750724), on 2026-12-25: the Starter alone, on `vulkan` for `arm64-v8a`, in
  Debug and Release with CMake 4.4.0. It runs to the end on the emulator, whose pages are 16 KB;
  linked for 4 KB, as in 1.4.0, the Debug build crashed there as it started.

  From Gradle, by hand on the same Mac on 2026-12-24: the Starter's `Android/` project, with Gradle
  9.9.4, the Android Gradle plugin 9.5.3, JDK 25, CMake 4.4.0, NDK r30 and both ABIs. The Debug APK
  built from a clean tree on `vulkan` and on `null`, and `vulkan` once more without the validation
  layer. The Release APK built on `vulkan`, unsigned, with ThinLTO: its object files are LLVM
  bitcode. On the emulator (`arm64-v8a`), the `vulkan` Debug app ran with the layer from its APK and
  no validation message, twice in one process; the `vulkan` Release app, signed by hand, the Debug
  app without the layer and the `null` app each ran to the end. On 2026-12-26 on a Windows 11
  machine with an NVIDIA GeForce RTX 3080 Ti, with Gradle 9.9.4, CMake 4.4.0, JDK 25 and NDK r30,
  the Debug APK for `vulkan` built from two clean copies (one without `xmake setup`, one after
  `xmake setup -P . --android`), each holding `arm64-v8a` and `x86_64`. Both apps ran on the
  `x86_64` emulator and printed the Starter's line; the second loaded the validation layer from its
  APK with no validation message. Not run: a phone, Android Studio, a Linux host; on `x86_64`, the
  Release and `null` apps; and on Windows, `assembleRelease`, the `null` app and the `arm64-v8a`
  half of the APKs.

  The project's own CI on macOS cross-builds, from the source tree, the consumer with the ImGui
  adapter on `vulkan` for `arm64-v8a` in Release with warnings as errors, and runs the Android
  configure cases; it runs no Android program.
