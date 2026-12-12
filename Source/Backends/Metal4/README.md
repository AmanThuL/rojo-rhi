# Source/Backends/Metal4

This directory holds the Metal 4 backend in C++ through metal-cpp, with no Objective-C source.

## What lives here

- Device and capabilities, queues, fences, buffers, heaps, textures, views, sparse tiles and
  timestamps live here.
- Command lists (copies, clears, barriers, render passes, draws, indirect draws), pipelines,
  shader libraries, the pipeline cache, the Metal-layer swapchain and MetalFX upscaler live here.
- `Kernels/` holds the backend's own Metal shaders, which the Metal toolchain compiles into the
  library. The backend builds on macOS only and is the default there (`--rojorhi_backend=metal4`).

## The rule

An entry that calls an autoreleasing factory opens an autorelease pool and retains what it keeps,
and so does every retire hook and destructor that holds Metal references.

## What must hold

- The device's header includes every other header of the backend, and none includes it.
- Each entry calls the core's check first, and no `ROJORHI_VU` lives here.
- With native validation off, Release recording takes no lock but the frame arena's page claim.
- `NativeHandles` and `CommitTiming` are test and timing seams, not for a consumer.

## What is not here

- The one unit that defines metal-cpp's tables lives in `Source/Backends/Metal4/MetalCpp/`.
- The shader module shared by every backend lives in `Shaders/RojoRHI/`.
- The backend's tests live in `Tests/Metal4`.
