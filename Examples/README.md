# Examples

Small, self-contained programs that show how RojoRHI is used. Each directory except `UIKit/` holds
its own `main.cpp` and any Slang shaders of its own (`UIKit/` holds `App.mm` and `Renderer.cpp`);
`Common/` holds the window and the native surface a
swapchain presents to (GLFW with a `CAMetalLayer` on macOS or an `HWND` on Windows, a
`NativeActivity` on Android), the swapchain on it and the shared frame loop, the camera and math
helpers, the ImGui overlay, and in `Common/Scene/` the procedural scene
`09_GpuDrivenScene`, `10_OcclusionCulling` and `12_ComposedFrame` draw. `Common/Occlusion/` holds
the two-phase occlusion culling of `10_OcclusionCulling` and `12_ComposedFrame`: its depth pyramid,
cull buffers, meshlet and vertex draw paths and their shaders. Its C++ is built once with the rest
of `Common/`; an example that uses it compiles the shaders into its own libraries, loads them and
records the frame, so `main.cpp` keeps the order of the passes and barriers. `02_Triangle` writes
the frame loop by hand on purpose to show every step.

| Example | What it shows |
|---|---|
| `01_HelloCompute` | Headless compute: buffers reached by address from a root block, the compute queue joined into the frame by a fence, readback |
| `02_Triangle` | A swapchain loop with no vertex layout and no binding: vertices pulled from per-frame upload memory by `pushRoot` |
| `03_BindlessTextures` | 256 textures drawn in one instanced draw, each instance picking its texture by heap index |
| `04_GpuDrivenCulling` | A compute pass culls 16,384 objects and writes counted indirect draws; each draw finds its object through `drawId`; an ImGui overlay shows the per-scope GPU timings and per-frame counters |
| `05_MeshShaders` | A task shader culls terrain patches and a mesh shader generates their geometry, with no vertex or index buffers |
| `06_AsyncCompute` | A particle simulation on the compute queue overlapping the graphics queue, ordered by two timeline fences; an ImGui overlay shows the per-scope GPU timings and per-frame counters |
| `07_Upscaling` | A jittered HDR scene with depth and motion vectors upscaled by the platform's temporal upscaler (MetalFX, FSR), then tone-mapped; an ImGui overlay shows the per-scope GPU timings and per-frame counters |
| `08_HeapsAndAliasing` | Two transient render targets aliased in one placement heap, the discard barrier that hands the memory from one to the other, and `--miss-barrier`, which leaves that barrier's source out so a Debug build's validation tracker stops it with `VU-rojo-sync-0017` |
| `09_GpuDrivenScene` | A procedural landscape of 65,025 objects on a terrain, in nine meshes and 65 materials reached through one reserved view range, culled in compute and drawn by one counted indirect draw |
| `10_OcclusionCulling` | The procedural landscape drawn in two phases: last frame's visible objects seed a reverse-Z depth pyramid, then a second pass adds newly visible objects; drawn through task and mesh shaders where the device supports indirect mesh tasks and through counted indirect draws elsewhere (or with `--vertex`); readback reports both draw counts beside the GPU timings |
| `11_SparseStreaming` | A 16384×16384 sparse texture streamed under a camera flying over a ground plane: the shader reports the tiles it wanted, the CPU maps them from a fixed pool of heap tiles, and every level that gains a tile is discarded and uploaded again in full, counted in the overlay apart from the new tiles |
| `12_ComposedFrame` | The landscape of 10 composed across the graphics and compute queues: culling and the pyramid on compute, both draws into a half-float target on graphics, then a motion pass that reprojects the depth by last frame's camera, the temporal upscaler the device lists (jittered, from half the output size) and a present pass onto the swapchain image and the overlay, ordered by two timeline fences that each one queue signals; `--one-queue` records the same passes on one list, `--vertex` forces the vertex path, `--unpaced` presents without waiting for the display and `--no-upscale` draws at the output size with no upscaler, as on a device that lists none (Vulkan today). The chain inside a frame is serial by data; what the second queue overlaps is frame N's first cull with the end of frame N−1's graphics work |

Debug builds run every example under the validation tracker, so a missing or wrong barrier stops
the program with the valid-usage identifier it breaks.

## Gallery

Frames from Release builds as 1280×720 window captures, on Metal 4 and on D3D12. `01_HelloCompute`
has no window. The frames of 04, 06 and 07 predate the overlay of scope timings and counters those
examples now draw.

### Metal 4

An Apple M4 Pro.

| | |
|---|---|
| ![02_Triangle on Metal 4](../docs/images/examples/02_Triangle-metal4.webp) | ![03_BindlessTextures on Metal 4](../docs/images/examples/03_BindlessTextures-metal4.webp) |
| `02_Triangle` | `03_BindlessTextures` |
| ![04_GpuDrivenCulling on Metal 4](../docs/images/examples/04_GpuDrivenCulling-metal4.webp) | ![05_MeshShaders on Metal 4](../docs/images/examples/05_MeshShaders-metal4.webp) |
| `04_GpuDrivenCulling` | `05_MeshShaders` |
| ![06_AsyncCompute on Metal 4](../docs/images/examples/06_AsyncCompute-metal4.webp) | ![07_Upscaling on Metal 4](../docs/images/examples/07_Upscaling-metal4.webp) |
| `06_AsyncCompute` | `07_Upscaling`, MetalFX from 640×360 |
| ![08_HeapsAndAliasing on Metal 4: two render targets aliased in one heap, composited side by side](../docs/images/examples/08_HeapsAndAliasing-metal4.webp) | ![09_GpuDrivenScene on Metal 4: 65,025 procedural objects on a terrain, culled and drawn by one counted indirect draw](../docs/images/examples/09_GpuDrivenScene-metal4.webp) |
| `08_HeapsAndAliasing` | `09_GpuDrivenScene` |
| ![10_OcclusionCulling on Metal 4: the procedural landscape behind a near occluder, drawn in two culling phases](../docs/images/examples/10_OcclusionCulling-metal4.webp) | ![11_SparseStreaming on Metal 4: a ground plane textured from a sparse texture, tile borders and coordinates near the camera and coarser levels toward the horizon](../docs/images/examples/11_SparseStreaming-metal4.webp) |
| `10_OcclusionCulling`, task and mesh shaders | `11_SparseStreaming` |
| ![12_ComposedFrame on Metal 4: the landscape composed across the graphics and compute queues, with the scope table of both queues](../docs/images/examples/12_ComposedFrame-metal4.webp) | |
| `12_ComposedFrame`, meshlet path on two queues, MetalFX from 640×360 to 1280×720 | |

### D3D12

An NVIDIA GeForce RTX 3080 Ti on driver 621.14, on the hardware adapter.

| | |
|---|---|
| ![02_Triangle on D3D12](../docs/images/examples/02_Triangle-d3d12.webp) | ![03_BindlessTextures on D3D12](../docs/images/examples/03_BindlessTextures-d3d12.webp) |
| `02_Triangle` | `03_BindlessTextures` |
| ![04_GpuDrivenCulling on D3D12](../docs/images/examples/04_GpuDrivenCulling-d3d12.webp) | ![05_MeshShaders on D3D12](../docs/images/examples/05_MeshShaders-d3d12.webp) |
| `04_GpuDrivenCulling` | `05_MeshShaders` |
| ![06_AsyncCompute on D3D12](../docs/images/examples/06_AsyncCompute-d3d12.webp) | ![07_Upscaling on D3D12](../docs/images/examples/07_Upscaling-d3d12.webp) |
| `06_AsyncCompute` | `07_Upscaling`, FSR from 640×360 |
| ![08_HeapsAndAliasing on D3D12: two render targets aliased in one heap, composited side by side](../docs/images/examples/08_HeapsAndAliasing-d3d12.webp) | ![09_GpuDrivenScene on D3D12: 65,025 procedural objects on a terrain, culled and drawn by one counted indirect draw](../docs/images/examples/09_GpuDrivenScene-d3d12.webp) |
| `08_HeapsAndAliasing` | `09_GpuDrivenScene` |
| ![10_OcclusionCulling on D3D12: the procedural landscape behind a near occluder, drawn in two culling phases](../docs/images/examples/10_OcclusionCulling-d3d12.webp) | ![11_SparseStreaming on D3D12: a ground plane textured from a sparse texture, tile borders and coordinates near the camera and coarser levels toward the horizon](../docs/images/examples/11_SparseStreaming-d3d12.webp) |
| `10_OcclusionCulling`, task and mesh shaders | `11_SparseStreaming` |
| ![12_ComposedFrame on D3D12: the landscape composed across the graphics and compute queues, with the scope table of both queues](../docs/images/examples/12_ComposedFrame-d3d12.webp) | |
| `12_ComposedFrame`, meshlet path on two queues, FSR from 640×360 to 1280×720 | |

## What each example uses

| Example | Swapchain | Root block | Compute | Compute queue and fences | Textures by heap index | Counted indirect draws | Task and mesh shaders | Depth | Scope timings | Temporal upscaler | Readback | Sparse texture |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `01_HelloCompute` | | ✓ | ✓ | ✓ | | | | | | | ✓ | |
| `02_Triangle` | ✓ | ✓ | | | | | | | | | | |
| `03_BindlessTextures` | ✓ | ✓ | | | ✓ | | | | | | | |
| `04_GpuDrivenCulling` | ✓ | ✓ | ✓ | | | ✓ | | ✓ | ✓ | | | |
| `05_MeshShaders` | ✓ | ✓ | | | | | ✓ | ✓ | | | | |
| `06_AsyncCompute` | ✓ | ✓ | ✓ | ✓ | | | | | ✓ | | | |
| `07_Upscaling` | ✓ | ✓ | | | ✓ | | | ✓ | ✓ | ✓ | | |
| `08_HeapsAndAliasing` | ✓ | ✓ | | | ✓ | | | | | | | |
| `09_GpuDrivenScene` | ✓ | ✓ | ✓ | | ✓ | ✓ | | ✓ | ✓ | | | |
| `10_OcclusionCulling` | ✓ | ✓ | ✓ | | ✓ | ✓ | ✓ | ✓ | ✓ | | ✓ | |
| `11_SparseStreaming` | ✓ | ✓ | | | ✓ | | | | ✓ | | ✓ | ✓ |
| `12_ComposedFrame` | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | |

## Building

The examples build on the `metal4` backend (macOS) and on the `d3d12` and `vulkan` backends
(Windows) and fetch GLFW through xmake; they also build for [Android](#android), and a standalone
UIKit triangle example builds for [iOS](#ios). A desktop build
builds the ImGui adapter (`Adapters/ImGui`) with Dear ImGui and its GLFW backend from
`ThirdParty/imgui`, which `xmake setup` fetches. After
`xmake setup`:

```
xmake f -m debug -y --rojorhi_examples=y
xmake
xmake run 04_GpuDrivenCulling
```

On Windows, add `--rojorhi_backend=d3d12` to the configure, or `--rojorhi_backend=vulkan`:

```
xmake f -m debug -y --rojorhi_backend=vulkan --rojorhi_examples=y
```

A Debug build on Vulkan runs under the Khronos validation layer. `07_Upscaling` needs a device that
lists an upscaler: MetalFX on Metal 4, FSR on D3D12 when `xmake setup` fetched FidelityFX. The
Vulkan backend lists none, so there the example prints that the device has no temporal upscaler and
exits.

`12_ComposedFrame` chooses its upscaler the same way, from the device's list, and on a device that
lists none it draws at the output size and says so in the overlay.

## Android

Each example also builds as an Android app, a `NativeActivity` with no Java. Android is not a
supported platform, and the apps have run on emulators, on a macOS and a Windows host, and on one
phone. After `xmake setup --android`, with the Android SDK's build-tools and a platform, and a JDK:

```
xmake f -p android -a arm64-v8a --ndk="$PWD/ThirdParty/android-ndk" --ndk_sdkver=34 -m debug \
    --rojorhi_backend=vulkan --rojorhi_examples=y -y
xmake build 02_Triangle
APP=build/android/arm64-v8a/debug/examples/02_Triangle
python3 Tools/android_apk.py $APP/lib02_Triangle.so \
    --add ThirdParty/android-layers/arm64-v8a/libVkLayer_khronos_validation.so
adb install -r $APP/02_Triangle.apk
adb shell am start -n org.rojorhi.example.triangle/android.app.NativeActivity
adb logcat -s rojorhi
```

For an `x86_64` image, write `x86_64` for `arm64-v8a` in all three places. On Windows the command is
`python`, `$PWD` is `%CD%` in a command prompt, and the lines above are for a POSIX shell.

The package is `org.rojorhi.example.` and the example's name in lower case without its number, such
as `org.rojorhi.example.composedframe`. Flags go in the intent's string extra `args`:

```
adb shell "am start -n org.rojorhi.example.composedframe/android.app.NativeActivity \
    --es args '--one-queue --no-upscale'"
```

An app reads them as it starts, so stop one that is running before you start it with other flags.

What an example does depends on what the device has. On the emulators:

| Example | There |
|---|---|
| `01_HelloCompute` | Prints its result, and the activity ends |
| `04`, `09` | On a Mac's, no indirect draw count: every record is zeroed each frame and drawn. A PC's has one |
| `10`, `12` | The same, on the vertex path; `12` lists no upscaler |
| `05_MeshShaders` | Says the device has no mesh shaders, and ends |
| `07_Upscaling` | Says the device has no temporal upscaler, and ends |
| `11_SparseStreaming` | Says the device has no sparse textures, and ends |

The overlay shows no GPU scope timings there. The layouts are the desktop ones, so a portrait screen
crops the sides of some, `03_BindlessTextures`'s grid among them.

- `Tools/android_apk.py` makes a debuggable APK, signed with a key it makes beside it. A device
  holding the app signed with another key refuses the install: uninstall it first. `--sdk` and
  `--java-home` name an SDK and a JDK it does not find itself.
- `--add` packages the Khronos validation layer. A Debug build asks for it and, without it, creates
  no device.
- The window arrives after the activity starts, so `Window`'s constructor handles events until it
  has one. The overlay's setup and `exitFailure` handle events too, as `poll` does.
- Android takes the window away on every pause. `Common/Android/` reports that through
  `Window::onSurfaceGoing`, where `WindowSwapchain` (in `Common/`) destroys the swapchain before the
  system has the window back; it creates another on the next surface
  ([chapter 11](../docs/spec/11-presentation-part2.md#pause-and-lost-surface)). A rotation that
  changes the window's size reaches the loop as a resized desktop window does: it calls
  `Swapchain::resize`.
- Most Android phones offer no present waits, so `WindowSwapchain` asks for `LatencyBound::Images`
  ([chapter 11](../docs/spec/11-presentation-part2.md#without-present-waits)). It presents without
  them where the device has present fences and a second graphics queue, in `PresentMode::Fifo`
  alone, and changes nothing where the default would work.
- The overlay uses Dear ImGui's Android backend, scaled to the screen's density, and takes touches.
  Dear ImGui and the adapter keep one state per process, so an activity waits for one that is still
  finishing to give up the overlay.
- On a rotated display the validation layer warns `WARNING-Swapchain-PreTransform` at each new
  swapchain: the backend asks for the identity pre-transform and leaves the rotation to the
  compositor.
- Escape (`adb shell input keyevent 111`) ends `main`, as does removing the app from the recent
  apps. Standard output and error go to logcat under the tag `rojorhi`.

## iOS

`Examples/UIKit/` builds one standalone app, `UIKitTriangle`, for the `metal4` backend with no GLFW
and no `Common/` targets. It shares `02_Triangle/Triangle.slang` and splits the pure C++23 renderer
(`Renderer.h`, `Renderer.cpp`) from a thin Objective-C++ UIKit host (`App.mm`, `Info.plist.in`).

iOS is not a supported platform, and no physical device has run this example, so drawing, rotation
and background handling are unverified. In the simulator, `createDevice` refuses because the
simulator has no Metal 4 GPU; the app stays open and shows the refusal message in the safe area.

After `xmake setup` on macOS, with the Metal toolchain installed:

```
# Simulator (ad hoc signed)
xmake f -p iphoneos -a arm64 --appledev=simulator -m debug --rojorhi_backend=metal4 \
    --rojorhi_examples=y -y
xmake build UIKitTriangle

# Device (unsigned)
xmake f -p iphoneos -a arm64 --appledev=iphone -m debug --rojorhi_backend=metal4 \
    --rojorhi_examples=y -y
xmake build UIKitTriangle
```

Both produce `build/iphoneos/arm64/debug/examples/UIKit/UIKitTriangle.app`. The device bundle is
left unsigned; change `CFBundleIdentifier` in `Examples/UIKit/Info.plist.in` to one your profile
covers, and sign it with your own team and provisioning profile before installing it on a device.

To install and run the simulator bundle on an already booted simulator (copy it to an internal path
first if your checkout lives on an external drive):

```
xcrun simctl install booted build/iphoneos/arm64/debug/examples/UIKit/UIKitTriangle.app
xcrun simctl launch --console booted org.rojorhi.example.uikit
```

`SIMCTL_CHILD_MTL_DEBUG_LAYER=1` enables the Metal debug layer for the launch.
