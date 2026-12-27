# 06. Pipelines: creation and dynamic state

**Status**: Accepted
**API version**: 1.4.2

This part of the pipelines chapter ([pipelines](06-pipelines.md)) defines compute pipelines,
pipeline creation, the pipeline cache and the dynamic state set on the command list.

- **Stutter control.** `createPipeline` is free-threaded and synchronous; RojoRHI creates no
  threads, so a consumer parallelizes creation on its own job system. A `PipelineCache` blob saved
  by the consumer and passed back at device creation skips recompilation. Counters report pipelines
  created, cache hits and misses, and compile time ([diagnostics](14-diagnostics.md)); the budget
  for hidden pipeline variants is zero on every backend. The mapping names a discarded creation.

### `ComputePipelineDesc`

```cpp
struct ComputePipelineDesc { ShaderEntry compute; std::string_view label; };
```

Describes a compute pipeline. The threadgroup size comes from the entry's `[numthreads]` attribute;
it is not part of the descriptor or of `dispatch`.

#### Valid usage
- `VU-rojo-pipeline-0013` `compute` is present.
- `VU-rojo-pipeline-0033` Where `Capabilities::float16` is false, `compute` does not need
  [16-bit floats](05-shader-abi-part5.md#16-bit-floating-point).
- `VU-rojo-pipeline-0034` `compute` needs no class of
  [wave operation](05-shader-abi-part5.md#wave-operations) that the device lacks in compute.
- `VU-rojo-pipeline-0030` The threadgroup of `compute` is at most `Limits::maxGroupSize` on each
  axis and `Limits::maxThreadsPerGroup` in total ([limits](15-formats-and-limits-part2.md#limits)),
  where its library records a size ([shader ABI](05-shader-abi-part4.md#packaged-shader-libraries)).

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::ComputePipelineDescriptor`, `setRequiredThreadsPerThreadgroup` with the threadgroup size the library declares for the entry | pipeline state stream: the global root signature and CS | `VkComputePipelineCreateInfo` |
| Cost | native | native | native |

### `Device::createPipeline`

```cpp
Result<Pipeline> Device::createPipeline(const GraphicsPipelineDesc& desc) noexcept;
Result<Pipeline> Device::createPipeline(const ComputePipelineDesc& desc) noexcept;
```

Creates a pipeline synchronously: on return the pipeline is complete and binding it never compiles.
The call is free-threaded and RojoRHI creates no threads for it; a consumer creates pipelines in
parallel on its own threads. The device's `PipelineCache` is consulted first; a hit skips
compilation. Compiler failure, driver refusal and out-of-memory return an error; descriptor misuse
asserts. The label defaults to the `rojorhi.` prefix ([fundamentals](01-fundamentals.md)).
Destroyed through `Device::destroy`.

#### Valid usage
- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::Archive::newRenderPipelineState` or `newComputePipelineState` on each archive of the passed blob in turn, until one serves the pipeline, else `MTL4::Compiler::newRenderPipelineState` or `MTL4::Compiler::newComputePipelineState`; plus `MTL::Device::newDepthStencilState`. On a recording device a pipeline the blob serves is then created by the compiler too, and one it does not serve is first created by the same call on a compiler with no serializer, and released. A vertex pipeline without a fragment entry that Metal refuses is created once more with rasterization the other way | `CreatePipelineState`, through `LoadPipeline` and `StorePipeline` on the pipeline library | `vkCreateGraphicsPipelines` or `vkCreateComputePipelines` with the device's pipeline cache where it has one, `VK_PIPELINE_CREATE_2_DESCRIPTOR_HEAP_BIT_EXT` and no pipeline layout (on the Android floor the one pipeline layout and no heap flag); on a device with `DeviceDesc::pipelineCacheData` cleared that opened a cache from `DeviceDesc::pipelineCache` ([`DeviceDesc`](02-device.md#devicedesc)), the first call passes `VK_PIPELINE_CREATE_2_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT` (on the Android floor `VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT`) and, where it returns `VK_PIPELINE_COMPILE_REQUIRED`, a second is made without that flag and without the cache; `Unsupported` for a task stage whose mesh entry reads the draw index ([`rojoRHI::drawId`](05-shader-abi-part3.md#rojorhidrawid)) |
| Compiles on | out of process; the call waits | the calling thread | driver-defined |
| Cost | costly: a vertex pipeline without a fragment entry whose first creation Metal refuses is created again with rasterization the other way. It is one with no depth format whose vertex entry returns a position, or one with a depth format whose vertex entry returns nothing. The refused creation was observed to take a median of 4 to 7 ms at every start, since Metal's shader cache does not shorten it. For an entry that returns a position, an archive that holds the pipeline was observed to answer the request that the compiler refuses, so a device that does not record takes the pipeline from it, creates none and pays no refusal. cheap where the passed blob holds more than one archive: each is asked in turn, at most one query for each, and again after a refusal, where native code can give the compiler the whole list. At 1, 4 and 16 archives the queries were observed to take a median of 0.03, 0.05 and 0.13 ms for a compute pipeline the blob serves and 0.06, 0.11 and 0.25 ms for a render pipeline, against 0.03 and 0.06 ms for the compiler with any of the three lists; for a pipeline the blob does not serve they took 0.06, 0.10 and 0.23 ms and 0.08, 0.17 and 0.46 ms, before the compile. native otherwise. On a recording device two kinds of pipeline are created twice, as native code that saves its pipelines would. One the passed blob does not serve is first created unrecorded: a pipeline compiled only by the recording compiler is observed to stay out of Metal's shader cache, and would compile again at every start. That was observed to add 0.02 to 0.11 ms for a pipeline that Metal's shader cache serves; Apple documents none of this. One the passed blob serves is taken from the archive and created again, so that the next blob holds it. That was observed to add a median of 0.004 to 0.012 ms. All figures: Apple M4 Pro, macOS 27.3.1 | native | native: on a device that opened a cache from `DeviceDesc::pipelineCache` with `DeviceDesc::pipelineCacheData` cleared, a creation call that returns `VK_PIPELINE_COMPILE_REQUIRED` is made once more without the cache. The refused call held its CPU thread for 4.3 µs for a compute pipeline (5.4 at most, after a creation that the cache served) and 18 µs for a graphics pipeline (162 at most, in the first process), before compiles of 3.8 and 8.5 ms: medians of ten processes, one small pipeline each and a cache of 6 KB (Intel Core i9-14900K with an RTX 3080 Ti, driver 621.14, Windows 11) |

### `PipelineCache`

```cpp
using PipelineCache = std::span<const std::byte>;   // DeviceDesc::pipelineCache
```

An opaque blob of compiled pipelines. The consumer saves the bytes returned by
`Device::pipelineCacheData` and passes them back through `DeviceDesc::pipelineCache`
([device](02-device.md)); an empty span means no cache. A blob from another backend, device,
driver or RojoRHI version is discarded as a cache miss and reported through the message callback;
it is never an error. The bytes are read during `createDevice`, so the caller keeps them valid and
unchanged until `createDevice` returns; no check can observe that lifetime, so it is a requirement
of this entry and not a rule.

#### Valid usage
- `VU-rojo-pipeline-0014` Retired in 0.1.0: The bytes passed through `DeviceDesc::pipelineCache`
  stay valid and unchanged until `createDevice` returns.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | The blob is a RojoRHI header (blob format, RojoRHI version, device name, OS version), then one `archive <bytes>` section per archive written, each a Metal 4 archive; any mismatch is the warning and a miss. Each archive is written to its own temporary file, checked with `MTL::Device::newBinaryArchive` and loaded with `MTL::Device::newArchive(NS::URL*)`; the compiler reads them at each look-up, so the files stay until the device is destroyed, each held with `flock(LOCK_SH)`, and `createDevice` removes the files a minute old that no process holds, which a crashed process leaves. Each creation looks up each with `MTL4::Archive::newRenderPipelineState` or `newComputePipelineState`, a hit when it returns a state; a non-recording device returns that state; a recording one releases it, and the compiler creates the pipeline with `MTL4::CompilerTaskOptions::setLookupArchives`, which serves the hit from the archive. Both kinds of device compile a miss with the same list | The blob is a RojoRHI header (blob format, RojoRHI version, library byte count), then the bytes of an `ID3D12PipelineLibrary1`; any header mismatch, or `ID3D12Device1::CreatePipelineLibrary` refusing the bytes (another adapter or driver), is the warning and an empty library. The device keeps a copy of the bytes, which the library reads in place, until it is destroyed. Each creation looks its stream up with `ID3D12PipelineLibrary1::LoadPipeline` under a 128-bit hash of its description and DXIL digests, a hit when it returns a state; a miss is created and stored with `StorePipeline`. A runtime that refuses even an empty library leaves the device without one: one warning, and every creation a miss | `vkCreatePipelineCache` with initial data, or `VK_KHR_pipeline_binary` |
| Cost | cheap: one file written at device creation for each archive in the blob; on a recording device a hit took 0.46 ms against 7.6 ms for a miss (one render pipeline, the whole creation, Apple M3 Max, validation layer off) | cheap: one copy of the library bytes, kept while the device lives | native |

### `Device::pipelineCacheData`

```cpp
Result<std::vector<std::byte>> Device::pipelineCacheData() noexcept;
```

Returns the current pipeline cache as a blob to save and pass back through
`DeviceDesc::pipelineCache` at a later `createDevice`. The blob covers every pipeline created on the
device so far. The call is free-threaded and may run concurrently with `createPipeline`; pipelines
created concurrently may be missing from the blob. Failing to serialize returns an error.

`DeviceDesc::pipelineCacheData` ([device](02-device.md), since 1.1.0), set by default, makes the
device record its pipelines for this call. With it cleared the call returns an empty blob, which is
not an error and, passed back, means no cache. Such a device is still served hits from
`DeviceDesc::pipelineCache`, so a consumer may ship a saved blob and record nothing new. A consumer
that never saves the blob clears the field: recording has a cost, in `DeviceDesc`'s mapping.

Advice, not a rule: save the blob only when `Counters::pipelineCacheMisses`
([diagnostics](14-diagnostics.md)) is above zero. Save once in a run, after the last creation. On
Metal 4 each save that recorded something adds an archive, and a creation asks them in turn. One
adds little. Each call there on a recording device is also observed to leave a folder in the user's
cache directory, and the blob holds what this device created, so a run that created fewer pipelines
writes a smaller one. A run with a miss can still do that, so create the full set before saving.
Where every creation is a miss, the advice changes nothing. On Metal 4 a blob was observed never to
serve the pipeline of a vertex entry that returns nothing (Apple M4 Pro, macOS 27.3.1): each is a
miss at every start, so save when the misses exceed their number.

#### Valid usage
- None.

#### Mapping
| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | The `MTL4::PipelineDataSetSerializer` (`CaptureBinaries`) set on the compiler descriptor records every pipeline compiled, hits included; `serializeAsArchiveAndFlushToURL` writes it to a temporary file, read back and removed; flushing empties the serializer, so the device keeps every archive it wrote and the blob is the header and all of them, the newest last | The header, then `ID3D12PipelineLibrary::GetSerializedSize` bytes written by `Serialize`, under the cache's lock; `library 0` when the device has no library | `vkGetPipelineCacheData`, or pipeline binaries |
| Cost | cheap: one file written and read under the cache's lock, held exclusively, so it waits for the recorded compilations in flight and holds back those that start, because Metal's serializer crashes when flushed while a compilation records into it; the backend's own kernels compile on a compiler without the serializer, so a device that created no pipeline and no upscaler returns the header alone | cheap: serialized under the cache's lock, which creations hold only around `LoadPipeline` and `StorePipeline` | native |

## Dynamic state

Dynamic state is the state a command list sets inside a render pass rather than baking it into a
pipeline; the set is what Metal 4, D3D12 and Vulkan all set on the command list. Depth-stencil and
blend state are deliberately absent: they stay in the pipeline, as D3D12 bakes them into it.

Dynamic state lives for one render pass ([command recording](07-command-recording.md)). At
`beginRenderPass` it starts as follows, and it persists across `setPipeline` except for topology:

| State | At `beginRenderPass` | Set by |
|---|---|---|
| Viewport | unset; a draw requires it | `setViewport` |
| Scissor | unset; a draw requires it | `setScissor` |
| Stencil reference | 0 | `setStencilReference` |
| Blend constants | 0, 0, 0, 0 | `setBlendConstants` |
| Topology | the list form of the pipeline's class, reset by every `setPipeline` | `setPrimitiveTopology` |
| Depth bias | 0, 0, 0 | `setDepthBias` |

D3D12 command-list state persists across render passes, so its backend writes the starting stencil
reference and blend constants at `beginRenderPass` where the list holds other values, and records
the zero depth bias; Metal 4 starts each render encoder fresh and Vulkan sets them as dynamic state.

### `CommandList::setViewport`

```cpp
struct Viewport {
    float x = 0.0f, y = 0.0f, width = 0.0f, height = 0.0f;   // framebuffer pixels, top-left origin
    float minDepth = 0.0f, maxDepth = 1.0f;
};
void CommandList::setViewport(const Viewport& viewport) noexcept;
```

Sets the single viewport. The origin is the top-left corner of the attachments and `y` grows
downwards; clip-space `+y` points up on every backend. Multiple viewports are absent.

D3D12 and Vulkan bound the rectangle, and no rule checks it in this version: outside their bounds
the viewport is not defined on that backend, and neither backend clamps it. D3D12 keeps each edge
(`x`, `y`, `x + width`, `y + height`) in [−32,768, 32,767], its `D3D12_VIEWPORT_BOUNDS_MIN` and
`_MAX`. Vulkan keeps each edge in the device's `viewportBoundsRange` and `width` and `height`
within its `maxViewportDimensions`, which cover the largest attachment and twice that on each side
(`VkPhysicalDeviceLimits`, 1.4.368). So a viewport with its edges in [−32,768, 32,767] and neither
side longer than `Limits::maxTextureDimension2D` is inside D3D12's bounds and the desktop Vulkan
floor's; on Android the range may be only [−8,192, 8,191]. Metal 4's bounds are *unverified*.

#### Valid usage
- `VU-rojo-pipeline-0015` Recorded inside a render pass.
- `VU-rojo-pipeline-0016` `width` and `height` are greater than zero.
- `VU-rojo-pipeline-0017` `minDepth` and `maxDepth` lie in `[0, 1]`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setViewport` | `RSSetViewports` | `vkCmdSetViewport` with negative height, so clip space stays `+y` up |
| Cost | native | native | native |

### `CommandList::setScissor`

```cpp
void CommandList::setScissor(const Rect2D& rect) noexcept;   // framebuffer pixels
```

Sets the single scissor rectangle; fragments outside it are discarded. `Rect2D` is defined in
[fundamentals](01-fundamentals-part2.md#rect2d).

#### Valid usage
- `VU-rojo-pipeline-0018` Recorded inside a render pass.
- `VU-rojo-pipeline-0019` `rect` lies within the render pass's `area`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setScissorRect` | `RSSetScissorRects` | `vkCmdSetScissor` |
| Cost | native | native | native |

### `CommandList::setStencilReference`

```cpp
void CommandList::setStencilReference(uint8_t reference) noexcept;
```

Sets the stencil reference for both faces, used by stencil compares and by `StencilOp::Replace`.
Separate front and back references are not part of this version.

#### Valid usage
- `VU-rojo-pipeline-0020` Recorded inside a render pass.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setStencilReferenceValue` | `OMSetStencilRef` | `vkCmdSetStencilReference` with `VK_STENCIL_FACE_FRONT_AND_BACK` |
| Cost | native | native | native |

### `CommandList::setBlendConstants`

```cpp
void CommandList::setBlendConstants(float r, float g, float b, float a) noexcept;
```

Sets the color read by `BlendFactor::Constant` and `BlendFactor::OneMinusConstant`.

#### Valid usage

- `VU-rojo-pipeline-0021` Recorded inside a render pass.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setBlendColor` | `OMSetBlendFactor` | `vkCmdSetBlendConstants` |
| Cost | native | native | native |

### `CommandList::setPrimitiveTopology`

```cpp
enum class PrimitiveTopology : uint8_t {
    PointList, LineList, LineStrip, TriangleList, TriangleStrip,
};
void CommandList::setPrimitiveTopology(PrimitiveTopology topology) noexcept;
```

Sets the exact topology for the following draws of the bound vertex pipeline. `setPipeline` resets
it to the list form of the pipeline's `PrimitiveClass` (`PointList`, `LineList` or
`TriangleList`). Primitive restart is not part of this version (see `CommandList::drawIndexed`).

#### Valid usage

- `VU-rojo-pipeline-0022` Recorded inside a render pass with a graphics pipeline bound that has a
  vertex stage.
- `VU-rojo-pipeline-0023` `topology` belongs to the bound pipeline's `PrimitiveClass`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | primitive type argument of each `MTL4::RenderCommandEncoder` draw, kept by the backend | `IASetPrimitiveTopology` | `vkCmdSetPrimitiveTopology` |
| Cost | native | native | native |

### `CommandList::setDepthBias`

```cpp
void CommandList::setDepthBias(float constant, float slopeScaled, float clamp) noexcept;
```

Sets the depth bias added to each fragment's depth: `constant` in units of the format's minimum
resolvable depth difference, plus `slopeScaled` times the polygon's maximum depth slope. A `clamp`
that is not zero bounds the sum from one side: a positive `clamp` is the largest bias a fragment
gets, and a negative `clamp` the smallest. The values apply only while the bound pipeline has
`RasterState::depthBias` set, and they persist across `setPipeline` until the render pass ends.
The backend re-issues them after a pipeline change where native state does not carry them: Metal 4
has no enable bit, so its backend sets a zero bias for pipelines without `depthBias` and restores
the values afterwards; D3D12 does not keep them across `SetPipelineState` on NVIDIA's driver (an
RTX 3080 Ti on driver 621.14 drops them, also between two `depthBias` pipelines; other vendors are
unverified), so its backend re-issues them at each `setPipeline` of a `depthBias` pipeline.

On D3D12, dynamic depth-bias values need the pipeline flag
`D3D12_PIPELINE_STATE_FLAG_DYNAMIC_DEPTH_BIAS` and the `DynamicDepthBiasSupported` cap, which
`createDevice` checks as part of the floor ([device](02-device.md#createdevice)); NVIDIA's driver
reports and honours it (an RTX 3080 Ti on driver 621.14), and other vendors' support is unverified.
Without it, dynamic values would mean hidden variants, against the zero-variant budget.

#### Valid usage

- `VU-rojo-pipeline-0024` Recorded inside a render pass.
- `VU-rojo-pipeline-0025` The bound graphics pipeline was created with `RasterState::depthBias`
  set.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setDepthBias` | `RSSetDepthBias` (`ID3D12GraphicsCommandList9`) | `vkCmdSetDepthBias` |
| Cost | cheap: values re-issued at a pipeline change | cheap: values re-issued at each `setPipeline` of a `depthBias` pipeline; needs `DynamicDepthBiasSupported`; verified on NVIDIA, other vendors unverified | native |
