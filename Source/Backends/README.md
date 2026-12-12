# Source/Backends

This directory holds the per-backend implementations of the library's public member functions.

## What lives here

- `Source/Backends/` holds `Null`, `Metal4`, `D3D12` and `Vulkan`, and no file of its own.
- Each backend defines the public member functions directly without a virtual interface.

## The rule

Only one backend is compiled per build, and a backend holds no check: each entry calls the core's
check first and then translates to the native API.

## What must hold

- No `ROJORHI_VU` appears under `Source/Backends/`; valid-usage checks live in `Source/Core/`
  and `Source/Base/`.
- A GPU backend's headers carry the same area names after its prefix: Device, Resources, Recording,
  Pipelines and Presentation. D3D12 and Vulkan add a Common header beneath them.
- `NativeHandles.h`, `CommitTiming.h`, `SubmitTiming.h` and `TestSeams.h` are seams of the tests and
  the timing harness: no consumer includes them, nor `Include/`, `Examples/` or `Adapters/`.
- With native validation off, recording a command list in a Release build takes no lock except to
  claim a frame-arena page and across a DLSS upscale.

## What is not here

- The shader module shared by every backend lives in `Shaders/RojoRHI/`.
- Each backend's tests live under `Tests/`.
