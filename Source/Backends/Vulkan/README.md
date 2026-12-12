# Source/Backends/Vulkan

This directory holds the Vulkan backend in namespace `rojoRHI::vulkan`.

## What lives here

- The loader and its hardware-floor checks, device, queues, timeline fences, memory, buffers,
  textures, views and descriptor heaps live here.
- Command lists, render passes, draws, timestamps, pipelines, the pipeline cache and the Win32
  swapchain live here.
- `--rojorhi_backend=vulkan` selects this backend; devices open on Windows 11 x64, while on
  x86-64 Linux the backend builds and `createDevice` refuses with `Unsupported`.

## The rule

The Vulkan headers are included without prototypes, and every Vulkan function is called through a
table loaded at run time.

## What must hold

- Each entry calls the core's check first, the backend holds no check, and the Common header sits
  beneath the backend's area headers.
- With native validation off, Release recording takes no lock but the frame arena's page claim.
- `TestSeams`, `NativeHandles` and `SubmitTiming` are test and timing seams, not for a consumer.
- The library reads no environment variable.

## What is not here

- The backend's tests and their Win32 windows live in `Tests/Vulkan` and `Tests/Support`.
- The shader module shared by every backend lives in `Shaders/RojoRHI/`.
