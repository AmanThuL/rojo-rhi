# Source/Backends/D3D12

This directory holds the D3D12 backend on the Agility SDK in namespace `rojoRHI::d3d12`.

## What lives here

- Loading, the debug layer, capture, queues, fences, buffers, textures, views, descriptor heaps
  and sparse tiles live here.
- Command lists (barriers, copies, draws, render passes), timestamps, root and command signatures,
  pipelines, the pipeline cache, the swapchain and upscalers (FSR, DLSS, XeSS) live here.
- `Kernels/` holds the backend's own HLSL, compiled and embedded. The backend builds on Windows
  only: `--rojorhi_backend=d3d12`, with `--rojorhi_d3d12_adapter` and `--rojorhi_d3d12_debug`.

## The rule

Each entry calls the core's check first and then translates; the backend holds no check.

## What must hold

- The Common header includes no other header of the backend, and every area header includes it.
- DLSS and XeSS code compiles only when its option is on (`--rojorhi_dlss=y`, `--rojorhi_xess=y`).
- With native validation off, Release recording takes no lock but the frame arena's page claim and,
  across a DLSS upscale, NGX's lock.
- `NativeHandles` and `SubmitTiming` are test and timing seams, not for a consumer.

## What is not here

- The backend's tests live in `Tests/D3D12`.
- The shader module shared by every backend lives in `Shaders/RojoRHI/`.
