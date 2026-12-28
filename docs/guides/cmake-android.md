# Building RojoRHI for Android with CMake

[The CMake build](cmake-consumer.md) cross-builds RojoRHI for Android with the NDK's toolchain file,
on the `null` and `vulkan` backends. `vulkan` compiles for `arm64-v8a` and `x86_64`; another ABI is
refused. A Vulkan device opens only in a build with the `sets` binding, the default there, on a GPU
and driver that meet Android's floor; elsewhere `createDevice` returns
`ErrorCategory::Unsupported`. Android is not a supported platform: a device has opened on the
emulator and, without the validation layer, on one phone.

```
cmake -S . -B build/android -G Ninja -DROJORHI_BACKEND=vulkan -DANDROID_ABI=arm64-v8a \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_PLATFORM=android-34
cmake --build build/android
```

- **The NDK.** `$NDK` is `ThirdParty/android-ndk`, which `xmake setup --android` fetches, or your
  own NDK. r30 is the one RojoRHI is tested with, on `android-34`.
- **16 KB pages.** Some 64-bit Android devices have them, and there a program or shared library
  aligned to 4 KB fails. Each target that links RojoRHI is linked for 16 KB, which also loads on
  4 KB pages. By default an NDK before r28 leaves whatever else you build at 4 KB. Use r28 or later,
  or r27 configured with `-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON`; `OFF` keeps RojoRHI's targets
  at 4 KB too. Libraries you did not build need the same alignment from whoever built them.
- **The backend.** On a macOS host, name it: the default there, `metal4`, is refused.
- **Host tools.** Python, git and the Slang compiler are the host's, and the Slang the build can
  fetch is the host's too.
- **Running.** The projects set up no Android launcher for `ctest`: copy the program to a device and
  run it there. The Starter can also be built as an app (below).
- **CMake 3.22.4 with r30.** The configure warns, and Release builds without link-time optimization:
  that CMake asks for the `gold` linker, which r30 lacks. CMake 4.4.0 links with it.
- **Gradle.** A project that names no CMake version gets its Android plugin's default, which can be
  older than 3.22.4. Name one; for link-time optimization, 4.4.0, the version verified here. The
  Starter's `Android/` is a Gradle project that builds RojoRHI this way, with `STARTER_ANDROID_APP`,
  and its README says what it needs. Its plugin's default build type for a release is
  `RelWithDebInfo`, so it names `Release`.

## The binding

`ROJORHI_VULKAN_BINDING` is xmake's `rojorhi_vulkan_binding`: `sets`, the default on Android, binds
through set 0 (plus set 1 for reading passes), and `heap`, the default elsewhere, through descriptor
heaps. A `heap` build compiles for Android and opens no device there. Away from Android, `sets` is a
test configuration, not a supported capability. Another value fails the configure.

A `sets` build loads shader libraries packaged for it, `<name>.sets.vklib`, so package yours that
way too. `rojorhi_embed_shader`, of `CMake/EmbedShader.cmake`, does it when called after RojoRHI is
added, as the ImGui adapter and the Starter do; `rojorhi_shader_target(<variable>)` gives the target
it packages for, to name your output directories by. A project that runs `Tools/package_shaders.py`
itself passes `--target vulkan-sets`.

## What builds

The consumer project under `Tests/CMake/Consumer/`, the ImGui adapter and the Starter build with the
toolchain arguments above. On `null` the two programs run to the end, and on `vulkan` with the
`sets` binding they run to the end on the Android emulator; in a `heap` build
`createDevice` refuses them. [The verification record](cmake-verification.md) says what has been
built and run.
