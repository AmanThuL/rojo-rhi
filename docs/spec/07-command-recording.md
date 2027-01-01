# 07. Command recording

**Status**: Accepted
**API version**: 1.6.0

A command list comes from a per-frame pool and returns to it when its frame retires. One thread
records one list at a time; many lists record in parallel and are submitted in order ([queues and
frames](10-queues-and-frames.md)). In Release builds recording takes no locks, except when a list
claims a new frame-arena page, for frame data, a debug scope's label or a backend's kernel
parameters ([fundamentals](01-fundamentals.md) names them); a Debug-tier check may lock the pool it
reads. Metal 4 columns
describe the implemented backend, D3D12 and Vulkan columns the backends
[conventions](00-conventions.md) describes. This chapter continues in [draws, dispatches and
scopes](07-command-recording-part2.md), [copies and fills](07-command-recording-part3.md) and
[render passes and clears](07-command-recording-part4.md), which holds `clearTexture`,
`beginRenderPass`, `endRenderPass` and a fragment's read of a color attachment of its own pass.

**Only render passes have scope.** Compute and copy commands are valid anywhere outside a render
pass; there is no `beginComputePass` or `beginCopyPass`. D3D12 and Vulkan have no encoders such
scopes would delimit. On Metal 4 the backend opens a compute encoder lazily on the first compute or
copy command and closes it at the next `beginRenderPass`, marked or timed scope boundary or `end`,
an ordering barrier or a render-target `clearTexture`. Copies record on the compute encoder, so
merged work avoids encoder switches and uses the lighter intra-encoder barrier, not the queue-level
one. Work inside one encoder is ordered only by barriers ([synchronization](09-synchronization.md)):
two dispatches, or a dispatch and a copy, without a barrier between them may overlap.

**Render passes perform no layout transitions.** Attachments arrive in their attachment layouts
through explicit barriers recorded before `beginRenderPass`. A `barrier` inside a render pass is
invalid, since D3D12 render passes and Vulkan dynamic rendering both restrict barriers. Since 1.4.3
a pass takes one barrier of its own, `colorReadBarrier`, which orders a fragment's read of a color
attachment against the pass's writes of it
([render passes](07-command-recording-part4.md#commandlistcolorreadbarrier)).

The rules in the entries combine into this summary:

| Command | Outside a render pass | Inside a render pass | Queue types |
|---|---|---|---|
| `setPipeline` with a compute pipeline | yes | no | Graphics, Compute |
| `setPipeline` with a graphics pipeline; dynamic state; draws | no | yes | Graphics |
| `dispatch`, `dispatchIndirect` | yes | no | Graphics, Compute |
| `copyBuffer`, `copyBufferToTexture`, `copyTextureToBuffer`, `copyTexture` | yes | no | all |
| `fillBuffer`, `clearTexture` | yes | no | Graphics, Compute |
| `barrier` | yes | no | all |
| `colorReadBarrier` | no | yes | Graphics |
| `beginScope`, `endScope` | yes | yes | all |

### `QueueType`

```cpp
enum class QueueType : uint8_t { Graphics, Compute, Copy };
```

The queue a command list is recorded for and submitted to. `Graphics` accepts every command,
`Compute` accepts compute, copy, fill, clear and scope commands, and `Copy` accepts copy and scope
commands, as the summary table shows.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | one `MTL4::CommandQueue` per type; Metal 4 queues are not typed | `D3D12_COMMAND_LIST_TYPE_DIRECT`, `COMPUTE`, `COPY` | queues of the one family with graphics and compute, which every type uses ([queues and frames](10-queues-and-frames.md)) |
| Cost | native | native | native |

### `Device::acquireCommandList`

```cpp
CommandList Device::acquireCommandList(QueueType type, std::string_view label) noexcept;  // per-frame pool
```

Returns a command list in the recording state from the open frame's pool. The list belongs to that
frame: it returns to the pool when the frame retires, and its handle is valid until then. A use of
the handle afterwards is undefined behaviour that no tier detects, since the pool may hand the same
list out again. The call is free-threaded. The label defaults to the `rojorhi.` prefix
([fundamentals](01-fundamentals.md)). Every list acquired in a frame is ended and submitted before
that frame's `Device::endFrame`, as `VU-rojo-device-0005` of
[`Device::endFrame`](02-device-part2.md#deviceendframe) requires.

#### Valid usage

- `VU-rojo-cmd-0001` Called between `Device::beginFrame` and `Device::endFrame`
  ([device](02-device.md)).

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | pooled `MTL4::CommandBuffer`, `MTL4::CommandBuffer::beginCommandBuffer` with the list's own `MTL4::CommandAllocator` of its frame slot, reset when the slot is reused | `Reset` with the list's own `ID3D12CommandAllocator` of its frame slot, reset when the slot is reused, and nothing more. The descriptor heaps and each global root signature wait for first use: whichever comes first of a graphics `setPipeline`, a dispatch and a storage clear sets the heaps, once a recording; the first graphics `setPipeline` then sets the graphics root signature and the first dispatch the compute one. A list that only copies, uploads or fills sets none of them | `vkBeginCommandBuffer` from a per-frame pool; for `Graphics` and `Compute` lists, then the descriptor heaps (on the Android floor `vkCmdBindDescriptorSets`, a `Graphics` list at both bind points) |
| Cost | native | native | native |

### `CommandList::end`

```cpp
void CommandList::end() noexcept;
```

Ends recording; the list records nothing further and is ready for `Queue::submit`. On Metal 4 it
carries a barrier still pending on the open encoder, or else on an encoder of its own, and ends it.

#### Valid usage

- `VU-rojo-cmd-0002` The list is recording: `end` has not been called on it.
- `VU-rojo-cmd-0003` No render pass is open; a render pass begins and ends in one list.
- `VU-rojo-cmd-0004` Every scope begun on the list has ended.
- `VU-rojo-cmd-0063` Every command other than `end` is recorded on a list that is recording: `end`
  has not been called on it.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | for a barrier still pending, `MTL4::CommandEncoder::updateFence` of the graphics queue's carry fence on a `Graphics` list that uses it (chapter 09) and `barrierAfterStages` on the open encoder when it waited for every source stage, else on a compute encoder that holds no command after `barrierAfterQueueStages` ([synchronization](09-synchronization-part2.md#commandlistbarrier)); `endEncoding` on each; then `MTL4::CommandBuffer::endCommandBuffer` | one `ResolveQueryData` per timestamp query heap the list used, then `Close` | one `vkCmdPipelineBarrier2` from `ALL_COMMANDS` and `MEMORY_WRITE` to `HOST`, the host visibility of the signal cell ([queues](10-queues-and-frames.md)), then `vkEndCommandBuffer` |
| Cost | native | native | native |

### `LoadOp`

```cpp
enum class LoadOp : uint8_t { Load, Clear, DontCare };
```

What an attachment holds when a render pass begins: its earlier contents, the attachment's clear
value, or undefined contents the pass must overwrite.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::LoadActionLoad`, `MTL::LoadActionClear`, `MTL::LoadActionDontCare` | `D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE`, `CLEAR`, `DISCARD` | `VK_ATTACHMENT_LOAD_OP_LOAD`, `CLEAR`, `DONT_CARE` |
| Cost | native | native | native |

### `StoreOp`

```cpp
enum class StoreOp : uint8_t { Store, DontCare };
```

Whether an attachment's rendered contents are kept when the render pass ends. With `DontCare` the
contents are undefined afterwards; a multisample resolve still happens.

#### Valid usage

- None.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::StoreActionStore`, `MTL::StoreActionDontCare`, or the resolve forms | `D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE`, `DISCARD`, or `RESOLVE` | `VK_ATTACHMENT_STORE_OP_STORE`, `DONT_CARE` |
| Cost | native | native | native |

### `ColorAttachment`

```cpp
struct ClearColor { float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f; };
struct ColorAttachment {
    Texture texture; uint32_t mip = 0, layer = 0;
    LoadOp load = LoadOp::Load; StoreOp store = StoreOp::Store; ClearColor clear;
    Texture resolve = {}; ClearColorUint clearUint;  // clearUint: since 1.1.0
    bool readInPass = false;                         // since 1.4.3
};
```

One color attachment: a single mip and array layer (a cube face counts as a layer) of `texture`.
`clear` is used when `load` is `Clear`; an unsigned-integer format takes `clearUint` (`ClearValue`).
A non-null `resolve` receives the average of the samples at the end of the pass, written to its mip
0 and layer 0. For an sRGB format, a device that reports
[`Capabilities::linearSrgbResolve`](02-device-part2.md#capabilities) (since 1.6.0, whose entry
gives the native sources per backend) averages linear values and encodes the mean; on any other
device the average may be taken of the stored codes. No native text bounds the rounding, so stored
codes may differ between GPUs. This is measured and not promised: with one
input only, both an RTX 3080 Ti (driver 621.14, D3D12
and Vulkan) and an Apple M4 Pro (Metal 4) stored the nearest code to the linear mean; other GPUs
are *unverified*. 3D textures are not attachments in 0.1.0. `readInPass` lets fragments
of the pass read the attachment at their own pixel
([render passes](07-command-recording-part4.md#reading-a-color-attachment-in-its-pass)); false is
the behaviour before 1.4.3, and a pass none of whose attachments sets it is recorded as before. For
a [`Transient`](04-textures-and-heaps-part3.md#transient-textures) `texture`, the defaults of `load`
(`Load`) and `store` (`Store`) are invalid; it may be a resolve source or a `readInPass` target,
never a resolve target.

#### Valid usage

- `VU-rojo-cmd-0005` `texture` was created with `TextureUsage::RenderTarget`, is not a 3D texture,
  and `mip` and `layer` lie within it.
- `VU-rojo-cmd-0006` Retired in 0.1.0: A non-null `resolve` requires `texture` to have more than
  one sample, and is a single-sample `RenderTarget` texture of the same format and of the extent of
  `texture` at `mip`, whose format capabilities report `resolve`. The capability is
  `VU-rojo-format-0003` ([formats and limits](15-formats-and-limits.md)); the rest is
  `VU-rojo-cmd-0071`.
- `VU-rojo-cmd-0071` A non-null `resolve` requires `texture` to have more than one sample, and is
  a single-sample `RenderTarget` texture of the same format and of the extent of `texture` at `mip`.
- `VU-rojo-cmd-0076` A non-null `resolve` is not a 3D texture.
- `VU-rojo-cmd-0007` At `beginRenderPass`, the subresource of an attachment without `readInPass`,
  and the resolve target, are in `Layout::ColorAttachment`
  ([synchronization](09-synchronization.md)). The tracker checks it.
- `VU-rojo-cmd-0078` When `readInPass` is true, `texture` was created with
  `TextureUsage::AttachmentRead`.
- `VU-rojo-cmd-0079` When `readInPass` is true, `texture` has one sample and `resolve` is null.
- `VU-rojo-cmd-0080` When `readInPass` is true, the format of `texture` is of the float class
  ([formats](15-formats-and-limits.md#format)): it is not an unsigned-integer format.
- `VU-rojo-cmd-0081` At `beginRenderPass`, the subresource of an attachment with `readInPass` is in
  `Layout::AttachmentRead`. Checked by the validation tracker.
- `VU-rojo-cmd-0089` When `texture` was created with `TextureUsage::Transient`, `load` is
  `LoadOp::Clear` or `LoadOp::DontCare`, and `store` is `StoreOp::DontCare`.
- `VU-rojo-cmd-0090` A non-null `resolve` was not created with `TextureUsage::Transient`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::RenderPassColorAttachmentDescriptor` (`setLevel`, `setSlice`, `setResolveTexture`) | `D3D12_RENDER_PASS_RENDER_TARGET_DESC` with a CPU render-target view | `VkRenderingAttachmentInfo`, resolve mode average |
| Resolve layout | layouts ignored | resolve target moved to `RESOLVE_DEST` and back by backend barriers | `COLOR_ATTACHMENT_OPTIMAL` |
| `readInPass` | nothing: the attachment is declared as before | unavailable: no texture has the usage | the attachment's `imageLayout` is `VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ`; the one image view carries the color attachment and the input attachment usage |
| `Transient` | `Clear` or `DontCare` and `DontCare` (or resolve); `MTL::StorageModeMemoryless` | `Clear` or `DontCare` and `DontCare` (or resolve); ordinary `Memory::Gpu` storage | `VK_ATTACHMENT_LOAD_OP_CLEAR` or `DONT_CARE` and `VK_ATTACHMENT_STORE_OP_DONT_CARE` on a transient image |
| Cost | native | cheap: backend-cached view per subresource and the resolve barriers | cheap: backend-cached image view per subresource |

### `DepthAttachment`

```cpp
struct DepthAttachment {
    Texture texture; uint32_t mip = 0, layer = 0;
    LoadOp load = LoadOp::Load; StoreOp store = StoreOp::Store; float clearDepth = 0.0f;
    LoadOp stencilLoad = LoadOp::DontCare; StoreOp stencilStore = StoreOp::DontCare;
    uint8_t clearStencil = 0;
};
```

The depth and stencil attachment of a render pass; a null `texture` means none. `load`, `store`
and `clearDepth` govern depth; the stencil fields govern stencil and are ignored for formats
without one. Depth resolve and read-only depth attachments are not part of 0.1.0. For a
[`Transient`](04-textures-and-heaps-part3.md#transient-textures) `texture`, the defaults of `load`
and `store` are invalid, and `stencilLoad` and `stencilStore` are checked only when the format has
a stencil plane (`Format::D32FloatS8`).

#### Valid usage

- `VU-rojo-cmd-0008` A non-null `texture` was created with `TextureUsage::DepthStencil` in a depth
  or depth-stencil format, and `mip` and `layer` lie within it.
- `VU-rojo-cmd-0009` `clearDepth` lies in `[0, 1]`.
- `VU-rojo-cmd-0010` At `beginRenderPass`, the subresource is in `Layout::DepthStencilWrite`.
  Checked by the validation tracker.
- `VU-rojo-cmd-0091` When `texture` is not null and was created with `TextureUsage::Transient`,
  `load` is `LoadOp::Clear` or `LoadOp::DontCare`, `store` is `StoreOp::DontCare`, and, when the
  format of `texture` has a stencil plane (`Format::D32FloatS8`), `stencilLoad` is `LoadOp::Clear`
  or `LoadOp::DontCare` and `stencilStore` is `StoreOp::DontCare`.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL::RenderPassDepthAttachmentDescriptor` and `MTL::RenderPassStencilAttachmentDescriptor` | `D3D12_RENDER_PASS_DEPTH_STENCIL_DESC` with a CPU depth-stencil view | `VkRenderingAttachmentInfo` for depth and for stencil |
| `Transient` | `Clear` or `DontCare` and `DontCare`; `MTL::StorageModeMemoryless` | `Clear` or `DontCare` and `DontCare`; ordinary `Memory::Gpu` storage | `VK_ATTACHMENT_LOAD_OP_CLEAR` or `DONT_CARE` and `VK_ATTACHMENT_STORE_OP_DONT_CARE` on a transient image |
| Cost | native | cheap: backend-cached view per subresource | cheap: backend-cached image view per subresource |

### `RenderPassDesc`

```cpp
struct RenderPassDesc {
    std::span<const ColorAttachment> colors; DepthAttachment depth; Rect2D area;
    std::string_view label;
};
```

The attachments of one render pass, the area it renders to, and the label of the scope the pass
forms. `Rect2D` is defined in [fundamentals](01-fundamentals-part2.md#rect2d).
Load and store operations may affect the whole attachment subresource, not only `area`, because
Metal 4 and D3D12 render passes carry no render area.

#### Valid usage

- `VU-rojo-cmd-0011` `colors` holds at most `Limits::maxColorAttachments` entries, and the pass
  has at least one attachment.
- `VU-rojo-cmd-0012` Every attachment has the same extent at its mip, and every attachment other
  than a resolve target has the same sample count.
- `VU-rojo-cmd-0013` `area` has non-zero width and height and lies within the attachments' extent.
- `VU-rojo-cmd-0014` No subresource appears twice among the attachments and resolve targets.
- `VU-rojo-cmd-0015` The color attachments' formats together take at most
  `Limits::maxColorBytesPerSample` bytes per sample, counted as
  [limits](15-formats-and-limits-part2.md#limits) defines: the sum of each format's bytes per texel.
- `VU-rojo-cmd-0082` An attachment with `readInPass` is one of the first four entries of `colors`:
  a fragment reads no color attachment at index 4 or above.

#### Mapping

| | Metal 4 | D3D12 | Vulkan |
|---|---|---|---|
| Call | `MTL4::RenderPassDescriptor`, one per list, on whose attachments a pass sets only the values that differ from what they hold; no render area | `BeginRenderPass` arguments; no render area | `VkRenderingInfo` with `renderArea` |
| Cost | native: a pass shaped like the list's last sets its textures alone, which took about 70 ns off the pass of a list that records one draw with a root block (Apple M3 Max, Release, 2026-10-20) | native | native |
