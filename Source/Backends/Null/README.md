# Source/Backends/Null

This directory holds the GPU-free backend used by tests on every platform.

## What lives here

- A device with queues and fences, and a command list that records and draws nothing, live here.
- A text format for shader libraries and the pipeline cache lives here.
- `--rojorhi_backend=null` selects it on any platform, and it is the default everywhere but macOS.

## The rule

This backend defines the public member functions and does nothing but call the core and give a
Null-specific answer.

## What must hold

- Every entry calls the core's check first, so the Null backend validates exactly as a GPU backend
  does, and no `ROJORHI_VU` lives here.
- Its queue executes nothing and its fences complete at once.
- A shader library of another ABI version is refused with `ShaderAbiMismatch`.

## What is not here

- The test cases that need this backend live in `Tests/Core` and `Tests/Null`.
- The validation tracker lives in `Source/Core/Tracker`.
