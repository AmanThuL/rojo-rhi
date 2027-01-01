# 07. Command recording: draws, dispatches and scopes

**Status**: Accepted
**API version**: 1.6.0

This part of the command-recording chapter ([command recording](07-command-recording.md)) defines
pipeline binding, direct draws and dispatches, and debug scopes. A shader finds its data through
the root block bound by `CommandList::setRoot` or `CommandList::pushRoot`
([shader ABI](05-shader-abi.md)); indirect forms are in [GPU-driven rendering](08-gpu-driven.md).
`rojoRHI::vertexIndex` excludes the first vertex and base vertex and `rojoRHI::instanceIndex` is
zero-based ([built-ins](05-shader-abi-part3.md#built-ins)), so no base value travels through a root
constant; a shader that needs a base carries it in its root.
A draw or dispatch with a zero count records nothing. It is still judged by every valid-usage rule
of its call, and it counts as a draw in the order rules of `CommandList::colorReadBarrier`. A draw
whose pipeline's fragment entry reads a color attachment of the open pass also meets the draw rules
of [`CommandList::colorReadBarrier`](07-command-recording-part4.md#commandlistcolorreadbarrier), as
does a draw that can write an attachment an earlier draw of the pass read.

### `CommandList::setPipeline`

```cpp
void CommandList::setPipeline(Pipeline pipeline) noexcept;
```

Binds a graphics pipeline inside a render pass or a compute pipeline outside one. Binding a
graphics pipeline resets the topology to the list form of its class. `beginRenderPass` and
`endRenderPass` both unbind the pipeline, so a dispatch after a render pass binds its pipeline
again. On Metal 4 binding a compute pipeline opens the lazy compute encoder if none is open. A
render pass opens only on a `Graphics` list (`VU-rojo-cmd-0016`), so the list clause of
`VU-rojo-cmd-0021` follows from its pass clause.

#### Valid usage

- `VU-rojo-cmd-0020` `pipeline` is a live `Pipeline`.
- `VU-rojo-cmd-0021` A graphics pipeline is bound inside a render pass on a `Graphics` list, and
  its color formats, depth format and sample count equal those of the pass's attachments, in
  order.
- `VU-rojo-cmd-0022` A compute pipeline is bound outside a render pass on a `Graphics` or `Compute`
  list.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::setRenderPipelineState` with the pipeline's depth-stencil and raster state, each set only where it differs from what the encoder holds (the winding only for a pipeline that culls, tests stencil or has a fragment entry, and never for a `Point` pipeline, whose one-vertex primitives have no winding to decide their face; a pipeline that tests neither depth nor stencil sends the device's untested depth-stencil state, Metal's default as an object, not null); a render encoder writes the root recorded last at `buffer(0)` of the list's argument table before each draw that is not an execute of an indirect command buffer, whose commands bind their own buffers, and each dispatch, unless this recording has already written it, so an encoder that only executes writes none; it binds that table to the vertex and fragment stages before its first such draw whose pipeline has an entry using any of `buffer(0)` to `buffer(3)` by the library's reflection ([shader ABI, part 4](05-shader-abi-part4.md#packaged-shader-libraries)); its first mesh pipeline with such an entry binds it to the object and mesh stages with one more `setArgumentTable`, since each bound stage costs every draw after a table write; before the pass's render encoder opens, the binding and the dynamic state wait in the list and are set when it opens. The list keeps the payloads of the last two pipeline handles it bound in the recording, so binding either again reads no handle table. Or `MTL4::ComputeCommandEncoder::setComputePipelineState`, set again at a dispatch when the encoder holds another | `SetPipelineState` unless the list holds the pipeline; for a vertex pipeline `IASetPrimitiveTopology` with its class's list form unless held, none for a mesh pipeline; for a `depthBias` pipeline `RSSetDepthBias` with the recorded values. Or `SetPipelineState` for a compute pipeline unless held | `vkCmdBindPipeline`; on the Android floor a pipeline whose fragment entry reads a color attachment also binds the open pass's set of input attachments, `vkCmdBindDescriptorSets` at set 1 with that pipeline's layout, as native code for the same read does |
| Cost | cheap: depth-stencil object and raster state set where they differ. Binding the table to the two mesh stages for every pass cost about 2 ns per draw that writes the root, binding null instead of the untested state about 1 to 1.5 ns per switch, and reading the handle table instead of the list's last two payloads about 1 to 2 ns per switch (Apple M3 Max, Release, 2026-10-20). A hit selects its payload without a branch: a branch on which of the two holds the handle, flipping at every switch, cost about 4 to 5 ns per switch once the vertex entry read the base vertex (at 100 switches a list and more; Apple M3 Max, Release, 2026-10-22) | native | native |

### `CommandList::draw`

```cpp
void CommandList::draw(uint32_t vertices, uint32_t instances = 1, uint32_t firstVertex = 0,
                       uint32_t firstInstance = 0) noexcept;
```

Draws `instances` instances of `vertices` vertices with the current topology. The shader pulls its
vertices; there is no vertex-input state.

#### Valid usage

- `VU-rojo-cmd-0023` Recorded inside a render pass with a graphics pipeline bound that has a vertex
  stage.
- `VU-rojo-cmd-0024` A viewport and a scissor have been set since `beginRenderPass`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::drawPrimitives` with a base instance of 0, since `firstInstance` is invisible to shaders, after binding the device's zero record at `buffer(3)` for `rojoRHI::drawId` when an indirect draw left another record there. The shortest form that says so: start and count for one instance, plus the instance count otherwise | `DrawInstanced` | `vkCmdDraw` |
| Cost | native | native | native |

### `IndexType`

```cpp
enum class IndexType : uint8_t { UInt16, UInt32 };
```

The width of each index in an index buffer: 16 or 32 bits.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::IndexTypeUInt16`, `MTL::IndexTypeUInt32` | `DXGI_FORMAT_R16_UINT`, `DXGI_FORMAT_R32_UINT` | `VK_INDEX_TYPE_UINT16`, `VK_INDEX_TYPE_UINT32` |
| Cost | native | native | native |

### `CommandList::drawIndexed`

```cpp
void CommandList::drawIndexed(Buffer indices, IndexType type, uint32_t count,
                              uint32_t instances = 1, uint32_t firstIndex = 0,
                              int32_t baseVertex = 0, uint32_t firstInstance = 0) noexcept;
```

Draws `count` indices read from `indices` starting at index `firstIndex`, each added to
`baseVertex`. The index buffer is a per-draw argument because hardware index fetch and the
post-transform cache are worth keeping. Primitive restart is not part of 0.1.0, so with a strip
topology no index read may equal the largest value of `type`; the indices are GPU data, so no tier
diagnoses that, and the result of such an index is undefined.

#### Valid usage

- `VU-rojo-cmd-0025` Recorded inside a render pass with a graphics pipeline bound that has a vertex
  stage, and with a viewport and a scissor set since `beginRenderPass`.
- `VU-rojo-cmd-0026` `indices` was created with `BufferUsage::Index`, and
  `(firstIndex + count)` indices of `type` lie within it.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::drawIndexedPrimitives`, index buffer by the GPU address and length read once at the buffer's creation, so the draw sends the buffer no message, with a base instance of 0 and the zero record as for `draw`; the shortest form that says so: no instance count for one instance and base vertex 0, no base vertex for base vertex 0 | `IASetIndexBuffer` with a view of the whole buffer by GPU virtual address, unless the list holds that view, then `DrawIndexedInstanced` with `firstIndex` as its start index | `vkCmdBindIndexBuffer3KHR`, which takes the index range by address, then `vkCmdDrawIndexed`. Android floor: `vkCmdBindIndexBuffer` at the range's offset, running to the end of its block, then `vkCmdDrawIndexed` |
| Cost | native | native | native |

### `CommandList::drawMeshTasks`

```cpp
void CommandList::drawMeshTasks(uint32_t x, uint32_t y, uint32_t z) noexcept;
```

Launches an `x` by `y` by `z` grid of task threadgroups when the pipeline has a task stage, or of
mesh threadgroups when it does not. Threadgroup sizes come from the entry points' `[numthreads]`.

#### Valid usage

- `VU-rojo-cmd-0027` Recorded inside a render pass with a graphics pipeline bound that has a mesh
  stage, and with a viewport and a scissor set since `beginRenderPass`.
- `VU-rojo-cmd-0028` `x`, `y` and `z` are each at most `Limits::maxMeshTaskGroups`, and their
  product at most `Limits::maxMeshTaskGroupsTotal`
  ([limits](15-formats-and-limits-part2.md#limits)).
- `VU-rojo-cmd-0077` The device reports `Capabilities::meshTasks` ([device](02-device.md)).

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderCommandEncoder::drawMeshThreadgroups`, threadgroup sizes from the pipeline | `DispatchMesh` | `vkCmdDrawMeshTasksEXT`; none on the Android floor, which reports `meshTasks` false |
| Cost | native | native | native |

### `CommandList::dispatch`

```cpp
void CommandList::dispatch(uint32_t x, uint32_t y, uint32_t z) noexcept;
```

Launches an `x` by `y` by `z` grid of threadgroups of the bound compute pipeline, whose size comes
from `[numthreads]`. On Metal 4 it records on the lazily opened compute encoder. Dispatches are not
ordered against each other or against copies without a barrier
([synchronization](09-synchronization.md)).

#### Valid usage

- `VU-rojo-cmd-0029` Recorded outside a render pass on a `Graphics` or `Compute` list.
- `VU-rojo-cmd-0030` A compute pipeline has been bound since the list began or since the last
  `endRenderPass`.
- `VU-rojo-cmd-0031` `x`, `y` and `z` are each at most `Limits::maxDispatchGroups`
  ([limits](15-formats-and-limits-part2.md#limits)).

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::ComputeCommandEncoder::dispatchThreadgroups` | `Dispatch` | `vkCmdDispatch` |
| Cost | native | native | native |

### `CommandList::beginScope`

```cpp
void CommandList::beginScope(std::string_view label) noexcept;
```

Opens a scope: on a device created with `DeviceDesc::debugMarkers` or `enableCapture`, a debug group
in captures, and on a device created with `DeviceDesc::scopeTimings` whose
`Capabilities::scopeTimings` is `true` ([device](02-device-part2.md#capabilities)), the first of a
pair of GPU timestamps. Scopes nest, are valid inside and outside render passes, and every render
pass forms its own scope; a scope with neither sends the driver nothing. A backend may leave a scope
inside a render pass untimed ([diagnostics](14-diagnostics.md)); Metal 4 does. The GPU time of each
scope of a timing device is read through `Device::scopeTimings` ([diagnostics](14-diagnostics.md)),
replacing per-pass timings. The Metal 4 backend labels each encoder after its enclosing scope on a
device with debug markers. On a tile-based GPU, scopes nested inside one render pass may report
coarse times. Where a queue cannot write timestamps (some D3D12 copy queues, some Vulkan transfer
families), a scope on a `Copy` list carries a debug marker on a device with debug markers, without
timing.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | nothing without `debugMarkers` and `scopeTimings`; otherwise, outside a render pass, `MTL4::CommandEncoder::endEncoding` on the open compute encoder, then `MTL4::CommandBuffer::pushDebugGroup` with `debugMarkers` and, with `scopeTimings`, `MTL4::CommandBuffer::writeTimestampIntoHeap` into the frame slot's counter heap ([diagnostics](14-diagnostics.md)); inside one, `MTL4::RenderCommandEncoder::pushDebugGroup` with `debugMarkers` on the render encoder, which opens if it has not and flushes any queued later counted draws, and no timestamp; with `scopeTimings` alone, nothing | `BeginEvent` with the label as NUL-terminated UTF-16 with `debugMarkers`, then, with `scopeTimings`, `EndQuery` with `D3D12_QUERY_TYPE_TIMESTAMP` into the list's own query heap, of `D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP` on a `Copy` list when `CopyQueueTimestampQueriesSupported`; without `scopeTimings` or such a heap a scope is the untimed event alone with `debugMarkers`, and nothing without | `vkCmdBeginDebugUtilsLabelEXT` with `debugMarkers` and, with `scopeTimings`, `vkCmdWriteTimestamp2` |
| Cost | cheap: with `debugMarkers` one debug group and with `scopeTimings` one timestamp, after the open encoder ends outside a pass, resolved once per frame; inside a pass one debug group with `debugMarkers` and no timestamp; none without either | cheap: with `debugMarkers` one event and with `scopeTimings` one query, the list's queries resolved once at its `end` | cheap: one query with `scopeTimings`, read once per frame |

### `CommandList::endScope`

```cpp
void CommandList::endScope() noexcept;
```

Closes the innermost open scope and writes its second timestamp, if it wrote a first. The scope a
render pass forms is closed by `endRenderPass`, never by `endScope`, and is not one of the open
scopes these rules count. Since `endRenderPass` requires every scope begun inside the pass to have
ended (`VU-rojo-cmd-0019`), only the inside-a-pass half of `VU-rojo-cmd-0033` can be broken.

#### Valid usage

- `VU-rojo-cmd-0032` A scope is open on this list.
- `VU-rojo-cmd-0033` The innermost open scope began inside the current render pass when recorded
  inside one, and outside any render pass when recorded outside.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | nothing without `debugMarkers` and `scopeTimings`; otherwise, outside a render pass, `MTL4::CommandEncoder::endEncoding` on the open compute encoder, then, with `scopeTimings`, `MTL4::CommandBuffer::writeTimestampIntoHeap`, and `MTL4::CommandBuffer::popDebugGroup` with `debugMarkers`; inside one, `MTL4::RenderCommandEncoder::popDebugGroup` with `debugMarkers` on the open render encoder after flushing any queued later counted draws, and no timestamp; with `scopeTimings` alone, nothing | `EndQuery` with `D3D12_QUERY_TYPE_TIMESTAMP` at the scope's second query, then `EndEvent` with `debugMarkers`; an untimed scope `EndEvent` alone with `debugMarkers`, and nothing without | `vkCmdEndDebugUtilsLabelEXT` with `debugMarkers` and, with `scopeTimings`, `vkCmdWriteTimestamp2` |
| Cost | cheap: with `debugMarkers` one debug group and with `scopeTimings` one timestamp, after the open encoder ends outside a pass; inside a pass one debug group with `debugMarkers` and no timestamp; none without either | cheap: with `debugMarkers` one event and with `scopeTimings` one query | cheap: one query with `scopeTimings` |
