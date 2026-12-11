# Source/Core

This directory holds the backend-neutral core of the library in namespace `rojoRHI::core`.

## What lives here

- Device state, counters, handle pools, records and memory (buffers, the frame arena, aliasing and
  sparse) live here.
- Textures, samplers, formats, scopes, pipelines, the shader-library format, fences, swapchains
  and upscalers live here.
- Command recording covers lists, copies, draws, render passes, barriers and accesses.

## The rule

A valid-usage check lives here, never in a backend, and a backend calls it from every entry it
defines, or the rule goes unchecked on that backend.

## What must hold

- Each `ROJORHI_VU` names one identifier of `docs/spec/` and has a death test.
- The core includes no platform or native header and nothing under `Source/Backends/`.
- A record's native payload belongs to the backend and the core never reads it.
- The lock order is the frame arena's mutex, then the buffer pool's.

## What is not here

- The validation tracker's internals live in `Source/Core/Tracker`.
- Creation of any native object lives in the backends under `Source/Backends/`.
- The cases that test the core alone live in `Tests/Core` and build on the Null backend.
